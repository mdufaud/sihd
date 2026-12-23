#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fuzz_helper.hpp>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <sihd/ssh/SshKey.hpp>
#include <sihd/ssh/SshSession.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>

#include "ssh_fuzz_helper.hpp"
#include <fuzzer/FuzzedDataProvider.h>

using namespace sihd::ssh;
using namespace sihd::sys;

namespace
{
constexpr std::string_view listed_type = "ssh-ed25519";

struct Context
{
        TmpDir tmp_dir;
        std::string authorized_keys;
        SshKey client_key;
        SshKey other_key;
        std::string listed;
        std::string other;
        test::FuzzSshServer server;
        std::unique_ptr<SshSession> client;

        Context()
        {
            authorized_keys = fs::combine(tmp_dir.path(), "authorized_keys");
            test::fuzz_check(client_key.generate(KeyType::Ed25519, 0).has_value(), "a client key is generated");
            test::fuzz_check(other_key.generate(KeyType::Ed25519, 0).has_value(), "another key is generated");
            listed = client_key.base64();
            other = other_key.base64();
            test::fuzz_check(server.server.set_authorized_keys_file(authorized_keys).has_value(),
                             "the server takes the authorized keys");
            server.start(tmp_dir.path());
        }

        bool is_accepted()
        {
            if (client == nullptr)
            {
                client = std::make_unique<SshSession>();
                server.connect(*client, tmp_dir.path());
            }
            const auto state = client->auth_key_try(client_key);
            test::fuzz_check(state.success() || state.denied() || state.partial(), "the server answers a key probe");
            return state.success();
        }
};

// only the options the server already applies may precede a key
bool are_options_applied(const std::string & token)
{
    constexpr std::array<std::string_view, 4> applied = {"no-port-forwarding",
                                                         "no-agent-forwarding",
                                                         "no-x11-forwarding",
                                                         "no-user-rc"};
    size_t start = 0;
    while (start <= token.size())
    {
        const size_t end = std::min(token.find(',', start), token.size());
        std::string option = token.substr(start, end - start);
        std::ranges::transform(option, option.begin(), [](unsigned char c) { return std::tolower(c); });
        if (!option.empty() && !std::ranges::contains(applied, option))
            return false;
        start = end + 1;
    }
    return true;
}

bool is_key_type(const std::string & token)
{
    return token == listed_type || token == "ssh-rsa";
}

struct Expectation
{
        bool must_accept = false;
        bool may_accept = false;
};

void expect_line(const std::vector<std::string> & tokens, const std::string & listed, Expectation & expectation)
{
    if (tokens.empty() || tokens[0].starts_with('#'))
        return;
    const auto type = std::ranges::find_if(tokens, is_key_type);
    if (type == tokens.end() || type + 1 == tokens.end() || *(type + 1) != listed)
        return;
    if (!std::all_of(tokens.begin(), type, are_options_applied))
        return;
    expectation.may_accept = true;
    // a type that does not match its key is left to libssh
    expectation.must_accept = expectation.must_accept || *type == listed_type;
}

void fuzz_lines(FuzzedDataProvider & provider, Context & context)
{
    const std::vector<std::string> fragments = {"#",
                                                "#disabled",
                                                "no-port-forwarding",
                                                "no-user-rc,No-X11-Forwarding",
                                                "no-pty",
                                                "restrict",
                                                "command=\"true\"",
                                                "from=\"10.0.0.1\"",
                                                "no-agent-forwarding,command=\"a",
                                                "b\"",
                                                std::string(listed_type),
                                                "ssh-rsa",
                                                context.listed,
                                                context.other,
                                                context.listed.substr(0, context.listed.size() / 2),
                                                "user@host"};
    Expectation expectation;
    std::string content;
    const int lines = provider.ConsumeIntegralInRange<int>(0, 4);
    for (int line = 0; line < lines; ++line)
    {
        std::vector<std::string> tokens;
        const int count = provider.ConsumeIntegralInRange<int>(0, 5);
        for (int index = 0; index < count; ++index)
            tokens.push_back(fragments[provider.ConsumeIntegralInRange<size_t>(0, fragments.size() - 1)]);
        for (const std::string & token : tokens)
            content += token + " ";
        content += "\n";
        expect_line(tokens, context.listed, expectation);
    }
    test::fuzz_check(fs::write_binary(context.authorized_keys, content).has_value(), "the keys are written");

    const bool accepted = context.is_accepted();
    test::fuzz_check(!accepted || expectation.may_accept, "a key is accepted only from a line that allows it");
    test::fuzz_check(accepted || !expectation.must_accept, "a listed key is accepted");
}

void fuzz_raw(FuzzedDataProvider & provider, Context & context)
{
    const std::string content = provider.ConsumeRemainingBytesAsString();
    test::fuzz_check(fs::write_binary(context.authorized_keys, content).has_value(), "the keys are written");
    // raw bytes cannot hold a key generated by this process
    test::fuzz_check(!context.is_accepted(), "a key that is not listed is refused");
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static Context *context = new Context();
    FuzzedDataProvider provider(data, size);
    if (provider.ConsumeBool())
        fuzz_lines(provider, *context);
    else
        fuzz_raw(provider, *context);
    return 0;
}
