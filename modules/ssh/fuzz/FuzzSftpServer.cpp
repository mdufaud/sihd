#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <fuzz_helper.hpp>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <sihd/ssh/SshChannel.hpp>
#include <sihd/ssh/SshSession.hpp>
#include <sihd/ssh/SshSubsystemSftp.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/util/Array.hpp>

#include "ssh_fuzz_helper.hpp"
#include <fuzzer/FuzzedDataProvider.h>

using namespace sihd::ssh;
using namespace sihd::sys;
using namespace sihd::util;

namespace
{
namespace stdfs = std::filesystem;

// sftp v3 packet types
constexpr uint8_t fxp_init = 1;
constexpr uint8_t fxp_open = 3;
constexpr uint8_t fxp_realpath = 16;
constexpr uint8_t fxp_version = 2;
constexpr uint8_t fxp_status = 101;
constexpr uint8_t fxp_attrs = 105;
constexpr uint32_t sentinel_id = 0xfffffff0;
constexpr int reply_timeout_ms = 10000;

struct Context
{
        TmpDir tmp_dir;
        stdfs::path root;
        stdfs::path outside;
        std::string secret;
        test::FuzzSshServer server;
        SshSession client;

        Context()
        {
            const stdfs::path base = stdfs::canonical(tmp_dir.path());
            root = base / "root";
            outside = base / "outside";
            // unknown to the fuzzer: a reply holding it read it from outside
            secret = "outside-" + base.filename().string() + "-" + std::to_string(::getpid());

            server.handler.set_subsystem_handler_callback(
                [this](SshSession *session, SshChannel *, std::string_view subsystem, bool, const WinSize &)
                    -> ISshSubsystemHandler * {
                    if (subsystem != "sftp")
                        return nullptr;
                    // without it each reply waits 40ms for the delayed ack of the client
                    const int no_delay = 1;
                    const int fd = ssh_get_fd(static_cast<ssh_session>(session->session()));
                    (void)::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &no_delay, sizeof(no_delay));
                    auto *sftp = new SshSubsystemSftp();
                    sftp->set_root_path(root.string());
                    return sftp;
                });
            server.start(tmp_dir.path());
            server.connect(client, tmp_dir.path());
            test::fuzz_check(client.auth_password(test::fuzz_password).success(), "a client authenticates");
        }

        // the client may have removed the owner rights of a directory
        void unlock_root() const
        {
            if (!stdfs::is_directory(stdfs::symlink_status(root)))
                return;
            stdfs::permissions(root, stdfs::perms::owner_all, stdfs::perm_options::add);
            for (const auto & entry : stdfs::recursive_directory_iterator(root))
            {
                if (stdfs::is_directory(entry.symlink_status()))
                    stdfs::permissions(entry.path(), stdfs::perms::owner_all, stdfs::perm_options::add);
            }
        }

        void reset() const
        {
            unlock_root();
            stdfs::remove_all(root);
            stdfs::remove_all(outside);
            stdfs::create_directories(root / "sub");
            stdfs::create_directories(outside);
            std::ofstream(root / "file") << "inside";
            std::ofstream(outside / "canary") << secret;
        }

        void check_jail() const
        {
            std::error_code error;
            std::vector<stdfs::path> entries;
            for (const auto & entry : stdfs::directory_iterator(outside, error))
                entries.push_back(entry.path().filename());
            test::fuzz_check(!error && entries.size() == 1 && entries[0] == "canary",
                             "nothing is created or removed outside the root");
            std::ifstream canary(outside / "canary");
            const std::string content {std::istreambuf_iterator<char>(canary), std::istreambuf_iterator<char>()};
            test::fuzz_check(content == secret, "a file outside the root is not written");
            struct stat st;
            test::fuzz_check(::lstat((outside / "canary").c_str(), &st) == 0 && (st.st_mode & 0777) == 0644,
                             "a file outside the root keeps its mode");
        }
};

void put_u32(std::string & out, uint32_t value)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        out += static_cast<char>(value >> shift);
}

void put_u64(std::string & out, uint64_t value)
{
    put_u32(out, static_cast<uint32_t>(value >> 32));
    put_u32(out, static_cast<uint32_t>(value));
}

void put_string(std::string & out, std::string_view value)
{
    put_u32(out, static_cast<uint32_t>(value.size()));
    out += value;
}

std::string packet(uint8_t type, const std::string & body)
{
    std::string out;
    put_u32(out, static_cast<uint32_t>(body.size() + 1));
    out += static_cast<char>(type);
    return out + body;
}

std::string make_path(FuzzedDataProvider & provider, const Context & context)
{
    const std::vector<std::string> fragments =
        {"", ".", "..", "sub", "file", "new", "link", "canary", "outside", context.outside.string()};
    std::string path = provider.ConsumeBool() ? "/" : "";
    const int count = provider.ConsumeIntegralInRange<int>(0, 5);
    for (int index = 0; index < count; ++index)
    {
        path += fragments[provider.ConsumeIntegralInRange<size_t>(0, fragments.size() - 1)];
        if (index + 1 < count)
            path += "/";
    }
    if (provider.ConsumeIntegralInRange<int>(0, 15) == 0)
        path += provider.ConsumeRandomLengthString(32);
    return path;
}

std::string make_handle(FuzzedDataProvider & provider)
{
    if (provider.ConsumeIntegralInRange<int>(0, 15) == 0)
        return provider.ConsumeRandomLengthString(16);
    return "sftp_handle_" + std::to_string(provider.ConsumeIntegralInRange<int>(1, 6));
}

void put_attributes(FuzzedDataProvider & provider, std::string & body)
{
    // size, uidgid, permissions, acmodtime
    const uint32_t flags = provider.ConsumeIntegral<uint8_t>() & 0x0f;
    put_u32(body, flags);
    if (flags & 0x01)
        put_u64(body, provider.ConsumeIntegralInRange<uint64_t>(0, 4096));
    if (flags & 0x02)
    {
        put_u32(body, provider.ConsumeIntegral<uint32_t>());
        put_u32(body, provider.ConsumeIntegral<uint32_t>());
    }
    if (flags & 0x04)
        put_u32(body, provider.ConsumeIntegral<uint32_t>());
    if (flags & 0x08)
    {
        put_u32(body, provider.ConsumeIntegral<uint32_t>());
        put_u32(body, provider.ConsumeIntegral<uint32_t>());
    }
}

std::string make_request(FuzzedDataProvider & provider, const Context & context, uint32_t id)
{
    // every sftp v3 request from open (3) to symlink (20), then extended (200)
    constexpr std::array<uint8_t, 19> types = {3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 200};
    const uint8_t type = provider.PickValueInArray(types);
    std::string body;
    put_u32(body, id);
    if (provider.ConsumeIntegralInRange<int>(0, 31) == 0)
    {
        body += provider.ConsumeRandomLengthString(64);
        return packet(type, body);
    }
    switch (type)
    {
        case fxp_open:
            put_string(body, make_path(provider, context));
            put_u32(body, provider.ConsumeIntegral<uint8_t>() & 0x3f);
            put_attributes(provider, body);
            break;
        case 4:
        case 8:
        case 12:
            put_string(body, make_handle(provider));
            break;
        case 5:
            put_string(body, make_handle(provider));
            put_u64(body, provider.ConsumeIntegral<uint64_t>());
            put_u32(body, provider.ConsumeIntegral<uint32_t>());
            break;
        case 6:
            put_string(body, make_handle(provider));
            put_u64(body, provider.ConsumeIntegralInRange<uint64_t>(0, 1 << 20));
            put_string(body, provider.ConsumeRandomLengthString(64));
            break;
        case 10:
            put_string(body, make_handle(provider));
            put_attributes(provider, body);
            break;
        case 9:
        case 14:
            put_string(body, make_path(provider, context));
            put_attributes(provider, body);
            break;
        case 18:
        case 20:
            put_string(body, make_path(provider, context));
            put_string(body, make_path(provider, context));
            break;
        case 200:
            put_string(body, provider.ConsumeBool() ? "posix-rename@openssh.com" : "statvfs@openssh.com");
            put_string(body, make_path(provider, context));
            put_string(body, make_path(provider, context));
            break;
        default:
            put_string(body, make_path(provider, context));
            break;
    }
    return packet(type, body);
}

uint32_t read_u32(std::string_view bytes)
{
    uint32_t value = 0;
    for (size_t index = 0; index < 4; ++index)
        value = value << 8 | static_cast<uint8_t>(bytes[index]);
    return value;
}

// replies read so far are whole packets of known types answering sent ids
struct Replies
{
        std::string pending;
        bool has_sentinel = false;

        void add(std::string_view chunk, const Context & context, uint32_t requests)
        {
            pending += chunk;
            while (pending.size() >= 4 && pending.size() - 4 >= read_u32(pending))
            {
                const uint32_t length = read_u32(pending);
                test::fuzz_check(length >= 5, "a reply has a type and an id");
                const std::string_view reply(pending.data() + 4, length);
                const auto type = static_cast<uint8_t>(reply[0]);
                if (type != fxp_version)
                {
                    test::fuzz_check(type >= fxp_status && type <= fxp_attrs, "a reply has a known type");
                    const uint32_t id = read_u32(reply.substr(1));
                    test::fuzz_check(id == sentinel_id || id < requests, "a reply answers a sent request");
                    has_sentinel = has_sentinel || id == sentinel_id;
                }
                test::fuzz_check(reply.find(context.secret) == std::string_view::npos,
                                 "no reply holds the content of a file outside the root");
                test::fuzz_check(reply.find(context.root.string()) == std::string_view::npos,
                                 "no reply holds the host path of the root");
                pending.erase(0, 4 + length);
            }
        }
};
} // namespace

// libssh 0.12 sftp_server_init() never frees the SSH_FXP_INIT message it reads: one leak per sftp session
extern "C" const char *__lsan_default_suppressions()
{
    return "leak:sftp_make_client_message\n";
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static Context *context = new Context();
    FuzzedDataProvider provider(data, size);
    context->reset();

    const bool raw_tail = provider.ConsumeIntegralInRange<int>(0, 7) == 0;
    std::string version;
    put_u32(version, 3);
    std::string stream = packet(fxp_init, version);
    uint32_t requests = 0;
    while (requests < 24 && provider.remaining_bytes() > 8)
        stream += make_request(provider, *context, requests++);

    if (raw_tail)
        stream += provider.ConsumeRemainingBytesAsString();
    else
    {
        std::string sentinel;
        put_u32(sentinel, sentinel_id);
        put_string(sentinel, ".");
        stream += packet(fxp_realpath, sentinel);
    }

    SshChannel channel;
    const auto opened = context->client.make_channel_session(channel);
    if (!opened)
        fprintf(stderr, "%s\n", opened.error().message.c_str());
    test::fuzz_check(opened.has_value(), "a channel opens");
    test::fuzz_check(channel.request_sftp().has_value(), "the sftp subsystem starts");
    test::fuzz_check(channel.write(ArrCharView(stream.data(), stream.size())) == static_cast<int>(stream.size()),
                     "the requests are sent");
    if (raw_tail)
        (void)channel.send_eof();

    Replies replies;
    ArrChar chunk;
    chunk.reserve(64 * 1024);
    // the server closes the channel on a request libssh cannot parse
    while (!replies.has_sentinel)
    {
        const int read = channel.read_timeout(chunk, raw_tail ? 50 : reply_timeout_ms);
        if (read <= 0)
        {
            test::fuzz_check(raw_tail || channel.is_eof() || !channel.is_open(), "the server answers or closes");
            break;
        }
        replies.add(std::string_view(chunk.data(), chunk.size()), *context, requests);
    }
    (void)channel.close();

    context->check_jail();
    return 0;
}
