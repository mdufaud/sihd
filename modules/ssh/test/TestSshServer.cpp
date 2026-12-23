#include <array>
#include <atomic>
#include <chrono>

#include <gtest/gtest.h>

#include <sihd/ssh/BasicSshServerHandler.hpp>
#include <sihd/ssh/SshChannel.hpp>
#include <sihd/ssh/SshCommand.hpp>
#include <sihd/ssh/SshKey.hpp>
#include <sihd/ssh/SshServer.hpp>
#include <sihd/ssh/SshSession.hpp>
#include <sihd/ssh/SshSubsystemExec.hpp>
#include <sihd/ssh/SshSubsystemFunction.hpp>
#include <sihd/ssh/SshSubsystemPty.hpp>
#include <sihd/sys/File.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Array.hpp>
#include <sihd/util/Handler.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Stopwatch.hpp>
#include <sihd/util/Worker.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/time.hpp>

#include "ssh_test_helpers.hpp"

namespace test
{
SIHD_LOGGER;
using namespace sihd::ssh;
using namespace sihd::util;
using namespace sihd::sys;

namespace
{

// stays open a while after the client end of file, counting its notifications
class EofCountingFunction: public SshSubsystemFunction
{
    public:
        EofCountingFunction(std::string_view command, std::atomic<int> & eofs):
            SshSubsystemFunction(command),
            _eofs(eofs)
        {
        }

        void on_eof() override
        {
            if (++_eofs == 1)
                _close_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        }

        bool is_running() const override { return _eofs == 0 || std::chrono::steady_clock::now() < _close_at; }

    private:
        std::atomic<int> & _eofs;
        std::chrono::steady_clock::time_point _close_at;
};

std::string announced_auth_methods(int port)
{
    SshSession client;
    if (!client.fast_connect(local_connect_options(port)))
        return "no connection";
    return client.auth_methods().str();
}

} // namespace

class TestSshServer: public ::testing::Test
{
    protected:
        TestSshServer() { LoggerManager::stream(); }

        virtual ~TestSshServer() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}

        static std::string read_until_closed(SshChannel & channel)
        {
            std::string output;
            ArrChar chunk;
            chunk.reserve(64 * 1024);
            while (channel.read_timeout(chunk, 5000) > 0)
                output.append(chunk.data(), chunk.size());
            return output;
        }
};

TEST_F(TestSshServer, test_password_auth_failure)
{
    SshServer server("test-ssh-server");
    BasicSshServerHandler handler;

    handler.add_allowed_user("testuser", "testpass");

    ASSERT_TRUE(server.set_port(0));
    ASSERT_TRUE(server.set_rsa_key(HOST_KEY_PATH));
    server.set_server_handler(&handler);

    Worker worker([&server] {
        server.start();
        return true;
    });
    ASSERT_TRUE(worker.start_sync_worker("ssh-server"));
    ASSERT_TRUE(server.wait_ready(std::chrono::seconds(1)));

    int port = server.get_port();
    ASSERT_GT(port, 0);

    SshSession client;
    ASSERT_TRUE(client.fast_connect(local_connect_options(port)).has_value());
    EXPECT_TRUE(client.connected());

    auto auth = client.auth_password("wrongpass");
    SIHD_LOG(info, "Auth status: {}", auth.str());
    EXPECT_TRUE(auth.denied());

    client.disconnect();

    server.stop();
    worker.stop_worker();

    EXPECT_EQ(handler.counters().auth_password_success, 0u);
    EXPECT_GE(handler.counters().auth_password_fail, 1u);
}

TEST_F(TestSshServer, test_server_issue_banner)
{
    SshServer server("test-ssh-server");
    BasicSshServerHandler handler;

    handler.add_allowed_user("testuser", "testpass");

    ASSERT_TRUE(server.set_port(0));
    ASSERT_TRUE(server.set_rsa_key(HOST_KEY_PATH));
    ASSERT_TRUE(server.set_banner("Welcome to SIHD SSH\n"));
    server.set_server_handler(&handler);

    Worker worker([&server] {
        server.start();
        return true;
    });
    ASSERT_TRUE(worker.start_sync_worker("ssh-server"));
    ASSERT_TRUE(server.wait_ready(std::chrono::seconds(1)));

    int port = server.get_port();
    ASSERT_GT(port, 0);

    SshSession client;
    ASSERT_TRUE(client.fast_connect(local_connect_options(port)).has_value());
    EXPECT_TRUE(client.connected());

    auto auth = client.auth_password("testpass");
    EXPECT_TRUE(auth.success());

    EXPECT_EQ(client.get_banner(), "Welcome to SIHD SSH\n");

    client.disconnect();

    server.stop();
    worker.stop_worker();
}

TEST_F(TestSshServer, test_pubkey_auth_success)
{
    SshKey client_pubkey;
    ASSERT_TRUE(client_pubkey.import_pubkey_file(CLIENT_PUBKEY_PATH).has_value());
    std::string pubkey_base64 = client_pubkey.base64();
    ASSERT_FALSE(pubkey_base64.empty());

    SshServer server("test-ssh-server");
    BasicSshServerHandler handler;

    handler.add_allowed_pubkey("testuser", pubkey_base64);

    ASSERT_TRUE(server.set_port(0));
    ASSERT_TRUE(server.set_rsa_key(HOST_KEY_PATH));
    server.set_server_handler(&handler);

    Worker worker([&server] {
        server.start();
        return true;
    });
    ASSERT_TRUE(worker.start_sync_worker("ssh-server"));
    ASSERT_TRUE(server.wait_ready(std::chrono::seconds(1)));

    int port = server.get_port();
    ASSERT_GT(port, 0);

    SshSession client;
    ASSERT_TRUE(client.fast_connect(local_connect_options(port)).has_value());
    EXPECT_TRUE(client.connected());

    auto auth = client.auth_key_file(CLIENT_KEY_PATH);
    SIHD_LOG(info, "Auth status: {}", auth.str());
    EXPECT_TRUE(auth.success());

    client.disconnect();

    server.stop();
    worker.stop_worker();

    EXPECT_EQ(handler.counters().auth_pubkey_success, 1u);
    EXPECT_EQ(handler.counters().auth_pubkey_fail, 0u);
}

TEST_F(TestSshServer, test_pubkey_auth_is_announced_when_a_key_is_allowed)
{
    SshServerHelper password_only("test-ssh-server-password-only");
    ASSERT_TRUE(password_only.start());
    SshServerHelper with_key("test-ssh-server-with-key");
    with_key.handler.add_allowed_pubkey("testuser", "key");
    ASSERT_TRUE(with_key.start());
    SshServerHelper with_callback("test-ssh-server-with-callback");
    with_callback.handler.set_auth_pubkey_callback([](SshSession *, std::string_view, const SshKey &) { return true; });
    ASSERT_TRUE(with_callback.start());

    // openssh only sends a key to a server that announces public key authentication
    EXPECT_EQ(announced_auth_methods(password_only.port), "password");
    EXPECT_EQ(announced_auth_methods(with_key.port), "password,publickey");
    EXPECT_EQ(announced_auth_methods(with_callback.port), "password,publickey");
}

TEST_F(TestSshServer, test_pubkey_auth_refuses_a_key_missing_from_authorized_keys)
{
    SshKey client_pubkey;
    ASSERT_TRUE(client_pubkey.import_pubkey_file(CLIENT_PUBKEY_PATH).has_value());
    SshKey host_pubkey;
    ASSERT_TRUE(host_pubkey.import_pubkey_file(HOST_PUBKEY_PATH).has_value());
    sihd::sys::TmpDir tmp_dir;
    const std::string authorized_keys = sihd::sys::fs::combine(tmp_dir.path(), "authorized_keys");
    ASSERT_TRUE(sihd::sys::fs::write(authorized_keys, "ssh-rsa " + host_pubkey.base64() + " host\n").has_value());

    SshServerHelper test_server("test-ssh-server-authorized-keys-refused");
    test_server.handler.add_allowed_pubkey("testuser", client_pubkey.base64());
    ASSERT_TRUE(test_server.server.set_authorized_keys_file(authorized_keys).has_value());
    ASSERT_TRUE(test_server.start());
    SshSession client;
    ASSERT_TRUE(client.fast_connect(local_connect_options(test_server.port)).has_value());

    const auto auth = client.auth_key_file(CLIENT_KEY_PATH);

    EXPECT_FALSE(auth.success());
    EXPECT_EQ(test_server.handler.counters().auth_pubkey_success, 0u);
}

TEST_F(TestSshServer, test_pubkey_auth_accepts_a_key_listed_in_authorized_keys)
{
    SshKey client_pubkey;
    ASSERT_TRUE(client_pubkey.import_pubkey_file(CLIENT_PUBKEY_PATH).has_value());
    sihd::sys::TmpDir tmp_dir;
    const std::string authorized_keys = sihd::sys::fs::combine(tmp_dir.path(), "authorized_keys");
    const std::string listing = "# keys\n\nno-port-forwarding,no-agent-forwarding ssh-ed25519 " + client_pubkey.base64()
                                + " client\n";
    ASSERT_TRUE(sihd::sys::fs::write(authorized_keys, listing).has_value());

    SshServerHelper test_server("test-ssh-server-authorized-keys-listed");
    test_server.handler.add_allowed_pubkey("testuser", client_pubkey.base64());
    ASSERT_TRUE(test_server.server.set_authorized_keys_file(authorized_keys).has_value());
    ASSERT_TRUE(test_server.start());
    SshSession client;
    ASSERT_TRUE(client.fast_connect(local_connect_options(test_server.port)).has_value());

    const auto auth = client.auth_key_file(CLIENT_KEY_PATH);

    EXPECT_TRUE(auth.success());
    EXPECT_EQ(test_server.handler.counters().auth_pubkey_success, 1u);
}

TEST_F(TestSshServer, test_pubkey_auth_refuses_a_key_whose_restriction_is_not_applied)
{
    SshKey client_pubkey;
    ASSERT_TRUE(client_pubkey.import_pubkey_file(CLIENT_PUBKEY_PATH).has_value());
    sihd::sys::TmpDir tmp_dir;
    const std::string authorized_keys = sihd::sys::fs::combine(tmp_dir.path(), "authorized_keys");

    for (const std::string_view restriction :
         {R"(command="/bin/true")", R"(from="10.0.0.1")", "restrict", "no-pty", "cert-authority"})
    {
        const std::string listing = fmt::format("{} ssh-ed25519 {} client\n", restriction, client_pubkey.base64());
        ASSERT_TRUE(sihd::sys::fs::write(authorized_keys, listing).has_value());
        SshServerHelper test_server("test-ssh-server-authorized-keys-restricted");
        test_server.handler.add_allowed_pubkey("testuser", client_pubkey.base64());
        ASSERT_TRUE(test_server.server.set_authorized_keys_file(authorized_keys).has_value());
        ASSERT_TRUE(test_server.start());
        SshSession client;
        ASSERT_TRUE(connect_without_auth(test_server, client));

        EXPECT_FALSE(client.auth_key_file(CLIENT_KEY_PATH).success()) << restriction;
    }
}

TEST_F(TestSshServer, test_multiple_sessions)
{
    SshServer server("test-ssh-server");
    BasicSshServerHandler handler;

    handler.add_allowed_user("user1", "pass1");
    handler.add_allowed_user("user2", "pass2");

    ASSERT_TRUE(server.set_port(0));
    ASSERT_TRUE(server.set_rsa_key(HOST_KEY_PATH));
    server.set_server_handler(&handler);

    Worker worker([&server] {
        server.start();
        return true;
    });
    ASSERT_TRUE(worker.start_sync_worker("ssh-server"));
    ASSERT_TRUE(server.wait_ready(std::chrono::seconds(1)));
    int port = server.get_port();
    ASSERT_GT(port, 0);

    SshSession client1;
    ASSERT_TRUE(client1
                    .fast_connect({.user = "user1",
                                   .host = "127.0.0.1",
                                   .port = port,
                                   .process_config = false,
                                   .accept_unknown_host = true})
                    .has_value());
    auto auth1 = client1.auth_password("pass1");
    ASSERT_TRUE(auth1.success());

    SshSession client2;
    ASSERT_TRUE(client2
                    .fast_connect({.user = "user2",
                                   .host = "127.0.0.1",
                                   .port = port,
                                   .process_config = false,
                                   .accept_unknown_host = true})
                    .has_value());
    auto auth2 = client2.auth_password("pass2");
    ASSERT_TRUE(auth2.success());

    SIHD_LOG(info, "Active sessions: {}", handler.session_count());
    EXPECT_EQ(handler.session_count(), 2u);

    client1.disconnect();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(handler.session_count(), 1u);

    client2.disconnect();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(handler.session_count(), 0u);

    server.stop();
    worker.stop_worker();

    EXPECT_EQ(handler.counters().auth_password_success, 2u);
    EXPECT_EQ(handler.counters().sessions_opened, 2u);
    EXPECT_EQ(handler.counters().sessions_closed, 2u);
}

TEST_F(TestSshServer, test_clients_stalled_in_key_exchange_leave_the_server_serving)
{
    auto server = make_test_server();
    ASSERT_NE(server, nullptr);
    std::array<SilentTcpClient, 3> silent_clients;
    for (auto & silent : silent_clients)
        ASSERT_TRUE(silent.connect(server->port));

    Stopwatch stopwatch;
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(*server, client));

    EXPECT_LT(stopwatch.time(), Duration(time::sec(2)));
}

TEST_F(TestSshServer, test_client_stalled_past_the_kex_timeout_is_dropped)
{
    SshServerHelper server;
    ASSERT_TRUE(server.server.set_kex_timeout(1));
    ASSERT_TRUE(server.start());

    SilentTcpClient silent;
    ASSERT_TRUE(silent.connect(server.port));

    EXPECT_TRUE(silent.closed_by_server(Duration(time::sec(3))));
}

TEST_F(TestSshServer, test_custom_auth_callback)
{
    SshServer server("test-ssh-server");
    BasicSshServerHandler handler;

    handler.set_auth_password_callback([](SshSession *, std::string_view user, std::string_view password) -> bool {
        SIHD_LOG(info, "Custom auth callback: user={}, pass={}", user, password);
        return user == "dynamic" && password == "secret";
    });

    ASSERT_TRUE(server.set_port(0));
    ASSERT_TRUE(server.set_rsa_key(HOST_KEY_PATH));
    server.set_server_handler(&handler);

    Worker worker([&server] {
        server.start();
        return true;
    });
    ASSERT_TRUE(worker.start_sync_worker("ssh-server"));
    ASSERT_TRUE(server.wait_ready(std::chrono::seconds(1)));
    int port = server.get_port();
    ASSERT_GT(port, 0);

    SshSession client;
    ASSERT_TRUE(client
                    .fast_connect({.user = "dynamic",
                                   .host = "127.0.0.1",
                                   .port = port,
                                   .process_config = false,
                                   .accept_unknown_host = true})
                    .has_value());
    auto auth = client.auth_password("secret");
    EXPECT_TRUE(auth.success());

    client.disconnect();

    server.stop();
    worker.stop_worker();

    EXPECT_EQ(handler.counters().auth_password_success, 1u);
}

TEST_F(TestSshServer, test_password_auth_third_attempt)
{
    auto test_server = make_test_server("test-ssh-server-attempts");
    ASSERT_NE(test_server, nullptr);

    SshSession client;
    ASSERT_TRUE(client.fast_connect(local_connect_options(test_server->port)).has_value());

    EXPECT_TRUE(client.auth_password("wrong1").denied());
    EXPECT_TRUE(client.auth_password("wrong2").denied());
    EXPECT_TRUE(client.auth_password("testpass").success());

    client.disconnect();
    test_server->stop();

    EXPECT_EQ(test_server->handler.counters().auth_password_fail, 2u);
    EXPECT_EQ(test_server->handler.counters().auth_password_success, 1u);
}

TEST_F(TestSshServer, test_third_password_failure_disconnects)
{
    auto test_server = make_test_server("test-ssh-server-third-failure");
    ASSERT_NE(test_server, nullptr);
    SshSession client;
    ASSERT_TRUE(connect_without_auth(*test_server, client));

    EXPECT_TRUE(client.auth_password("wrong1").denied());
    EXPECT_TRUE(client.auth_password("wrong2").denied());
    EXPECT_FALSE(client.auth_password("wrong3").success());

    EXPECT_FALSE(client.auth_password("testpass").denied());
    EXPECT_FALSE(client.connected());
}

TEST_F(TestSshServer, test_throwing_auth_callback_refuses_and_keeps_serving)
{
    auto test_server = make_test_server("test-ssh-server-throwing-callback");
    ASSERT_NE(test_server, nullptr);
    test_server->handler.set_auth_password_callback(
        [](SshSession *, std::string_view, std::string_view password) -> bool {
            if (password == "throw")
                throw std::runtime_error("auth backend is down");
            return password == "testpass";
        });
    SshSession refused;
    SshSession accepted;
    ASSERT_TRUE(connect_without_auth(*test_server, refused));

    EXPECT_FALSE(refused.auth_password("throw").success());

    EXPECT_TRUE(connect_to_test_server(*test_server, accepted));
}

TEST_F(TestSshServer, test_connections_without_authentication_are_capped)
{
    constexpr size_t default_max_sessions = 100;
    auto test_server = make_test_server("test-ssh-server-session-cap");
    ASSERT_NE(test_server, nullptr);
    std::vector<std::unique_ptr<SilentTcpClient>> clients;
    for (size_t idx = 0; idx < default_max_sessions; ++idx)
    {
        clients.emplace_back(std::make_unique<SilentTcpClient>());
        ASSERT_TRUE(clients.back()->connect(test_server->port));
    }

    SilentTcpClient one_too_many;
    ASSERT_TRUE(one_too_many.connect(test_server->port));

    EXPECT_TRUE(one_too_many.closed_by_server(Duration(time::sec(2))));
}

TEST_F(TestSshServer, test_max_sessions_frees_a_place_when_a_session_ends)
{
    SshServerHelper test_server("test-ssh-server-max-sessions");
    test_server.server.set_max_sessions(1);
    ASSERT_TRUE(test_server.start());
    SshSession only_one;
    ASSERT_TRUE(connect_to_test_server(test_server, only_one));

    SilentTcpClient refused;
    ASSERT_TRUE(refused.connect(test_server.port));
    EXPECT_TRUE(refused.closed_by_server(Duration(time::sec(2))));

    only_one.disconnect();
    ASSERT_TRUE(test_server.handler.wait_closed_session(Duration(time::sec(5))));

    SshSession next;
    EXPECT_TRUE(connect_to_test_server(test_server, next));
}

TEST_F(TestSshServer, test_auth_timeout_drops_only_the_client_not_authenticated)
{
    SshServerHelper test_server("test-ssh-server-auth-timeout");
    ASSERT_TRUE(test_server.server.set_auth_timeout(std::chrono::seconds(1)));
    ASSERT_TRUE(test_server.start());
    SshSession authenticated;
    SshSession waiting;
    ASSERT_TRUE(connect_to_test_server(test_server, authenticated));
    ASSERT_TRUE(connect_without_auth(test_server, waiting));

    ASSERT_TRUE(test_server.handler.wait_closed_session(Duration(time::sec(5))));

    EXPECT_FALSE(waiting.auth_password("testpass").success());
    SshCommand command = authenticated.make_command();
    EXPECT_TRUE(command.execute("exit 0").has_value());
}

TEST_F(TestSshServer, test_channels_of_a_session_are_capped)
{
    constexpr size_t default_max_channels = 256;
    auto test_server = make_test_server("test-ssh-server-channel-cap");
    ASSERT_NE(test_server, nullptr);
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(*test_server, client));

    std::vector<std::unique_ptr<SshChannel>> channels;
    for (size_t idx = 0; idx < default_max_channels + 1; ++idx)
    {
        auto channel = std::make_unique<SshChannel>();
        if (!client.make_channel_session(*channel).has_value())
            break;
        channels.emplace_back(std::move(channel));
    }

    EXPECT_EQ(channels.size(), default_max_channels);
}

TEST_F(TestSshServer, test_closed_channels_leave_room_for_new_ones)
{
    constexpr size_t default_max_channels = 256;
    auto test_server = make_test_server("test-ssh-server-channel-release");
    ASSERT_NE(test_server, nullptr);
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(*test_server, client));

    size_t opened = 0;
    for (size_t idx = 0; idx < default_max_channels + 44; ++idx)
    {
        SshChannel channel;
        if (!client.make_channel_session(channel).has_value())
            break;
        ++opened;
        ASSERT_TRUE(channel.close().has_value());
    }

    EXPECT_EQ(opened, default_max_channels + 44);
}

TEST_F(TestSshServer, test_closed_channels_held_by_the_handler_leave_room_for_new_ones)
{
    class HoldingHandler: public BasicSshServerHandler
    {
        public:
            bool on_channel_closed(SshServer *, SshSession *, SshChannel *) override { return false; }
    };

    constexpr size_t max_channels = 2;
    HoldingHandler handler;
    SshServerHelper test_server("test-ssh-server-held-channels");
    test_server.server.set_max_channels(max_channels);
    ASSERT_TRUE(test_server.start_with(handler));
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(test_server, client));

    size_t opened = 0;
    for (size_t idx = 0; idx < max_channels * 4; ++idx)
    {
        SshChannel channel;
        if (!client.make_channel_session(channel).has_value())
            break;
        ++opened;
        ASSERT_TRUE(channel.close().has_value());
    }

    EXPECT_EQ(opened, max_channels * 4);
}

TEST_F(TestSshServer, test_max_auth_attempts_is_settable)
{
    SshServerHelper test_server("test-ssh-server-auth-attempts");
    test_server.server.set_max_auth_attempts(1);
    ASSERT_TRUE(test_server.start());
    SshSession client;
    ASSERT_TRUE(connect_without_auth(test_server, client));

    EXPECT_FALSE(client.auth_password("wrong").success());

    EXPECT_TRUE(test_server.handler.wait_closed_session(Duration(time::sec(5))));
}

TEST_F(TestSshServer, test_bounds_refuse_misuse)
{
    SshServerHelper test_server("test-ssh-server-bounds");
    const auto negative = test_server.server.set_auth_timeout(std::chrono::seconds(-1));
    ASSERT_FALSE(negative.has_value());
    EXPECT_EQ(negative.error().code, ErrorCode::invalid_argument);

    ASSERT_TRUE(test_server.start());

    EXPECT_THROW((void)test_server.server.set_auth_timeout(std::chrono::seconds(1)), std::logic_error);
    EXPECT_THROW(test_server.server.set_max_sessions(1), std::logic_error);
    EXPECT_THROW(test_server.server.set_max_channels(1), std::logic_error);
    EXPECT_THROW(test_server.server.set_max_auth_attempts(1), std::logic_error);
}

TEST_F(TestSshServer, test_exec_child_inherits_no_socket)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "lists /proc/self/fd";

    auto test_server = make_test_server("test-ssh-server-exec-fds");
    ASSERT_NE(test_server, nullptr);
    SshSession other_client;
    ASSERT_TRUE(connect_to_test_server(*test_server, other_client));
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(*test_server, client));
    SshChannel channel;
    ASSERT_TRUE(client.make_channel_session(channel).has_value());

    ASSERT_TRUE(
        channel.request_exec("for fd in /proc/self/fd/*; do readlink $fd; done | grep socket; echo done").has_value());

    EXPECT_EQ(read_until_closed(channel), "done\n");
}

TEST_F(TestSshServer, test_exec_stdin_backlog_is_bounded)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "no sleep on windows";

    constexpr size_t offered_size = 32 * 1024 * 1024;
    constexpr size_t max_backlog_size = 8 * 1024 * 1024;
    auto test_server = make_test_server("test-ssh-server-stdin-backlog");
    ASSERT_NE(test_server, nullptr);
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(*test_server, client));
    SshChannel channel;
    ASSERT_TRUE(client.make_channel_session(channel).has_value());
    ASSERT_TRUE(channel.request_exec("sleep 2").has_value());

    const std::string chunk(64 * 1024, 'x');
    size_t accepted_size = 0;
    while (accepted_size < offered_size)
    {
        const int written = channel.write(ArrCharView(chunk.data(), chunk.size()));
        if (written <= 0)
            break;
        accepted_size += static_cast<size_t>(written);
    }

    EXPECT_LT(accepted_size, max_backlog_size);
}

TEST_F(TestSshServer, test_exec_forwards_stdin)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "no cat on windows";

    auto test_server = make_test_server("test-ssh-server-exec-stdin");
    ASSERT_NE(test_server, nullptr);
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(*test_server, client));
    SshChannel channel;
    ASSERT_TRUE(client.make_channel_session(channel).has_value());
    ASSERT_TRUE(channel.request_exec("cat").has_value());

    // larger than a pipe: the server feeds the child while it forwards its output
    const std::string input(300 * 1024, 'x');
    ASSERT_EQ(channel.write(ArrCharView(input.data(), input.size())), (int)input.size());
    ASSERT_TRUE(channel.send_eof().has_value());
    // a slow client: the output outgrows its window before it reads
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const std::string output = read_until_closed(channel);

    EXPECT_EQ(output.size(), input.size());
    EXPECT_TRUE(output == input);
}

TEST_F(TestSshServer, test_handler_gets_the_client_eof_once)
{
    auto test_server = make_test_server("test-ssh-server-eof-once");
    ASSERT_NE(test_server, nullptr);
    std::atomic<int> eofs = 0;
    test_server->handler.set_exec_handler_callback(
        [&eofs]([[maybe_unused]] SshSession *session,
                [[maybe_unused]] SshChannel *channel,
                std::string_view command,
                [[maybe_unused]] bool has_pty,
                [[maybe_unused]] const WinSize & winsize) -> ISshSubsystemHandler * {
            auto *function = new EofCountingFunction(command, eofs);
            function->set_callback([](const std::string &) {
                return SshSubsystemFunction::Result {.output = {}, .error_output = {}, .exit_code = 0};
            });
            return function;
        });
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(*test_server, client));
    SshChannel channel;
    ASSERT_TRUE(client.make_channel_session(channel).has_value());
    ASSERT_TRUE(channel.request_exec("eof").has_value());

    ASSERT_TRUE(channel.send_eof().has_value());
    (void)read_until_closed(channel);

    EXPECT_EQ(eofs, 1);
}

TEST_F(TestSshServer, test_function_output_larger_than_the_window)
{
    auto test_server = make_test_server("test-ssh-server-function-window");
    ASSERT_NE(test_server, nullptr);
    // far more than the client window: the server session never blocks on a full window
    const std::string expected(8 * 1024 * 1024, 'x');
    test_server->handler.set_exec_handler_callback(
        [&expected]([[maybe_unused]] SshSession *session,
                    [[maybe_unused]] SshChannel *channel,
                    std::string_view command,
                    [[maybe_unused]] bool has_pty,
                    [[maybe_unused]] const WinSize & winsize) -> ISshSubsystemHandler * {
            auto *function = new SshSubsystemFunction(command);
            function->set_callback([&expected](const std::string &) {
                return SshSubsystemFunction::Result {.output = expected, .error_output = {}, .exit_code = 0};
            });
            return function;
        });
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(*test_server, client));
    SshChannel channel;
    ASSERT_TRUE(client.make_channel_session(channel).has_value());

    ASSERT_TRUE(channel.request_exec("big").has_value());
    const std::string output = read_until_closed(channel);

    EXPECT_EQ(output.size(), expected.size());
    EXPECT_TRUE(output == expected);
}

TEST_F(TestSshServer, test_buffered_exec_output_larger_than_the_window)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "the command reads /dev/zero";

    auto test_server = make_test_server("test-ssh-server-buffered-exec-window");
    ASSERT_NE(test_server, nullptr);
    test_server->handler.set_exec_handler_callback(
        []([[maybe_unused]] SshSession *session,
           [[maybe_unused]] SshChannel *channel,
           std::string_view command,
           [[maybe_unused]] bool has_pty,
           [[maybe_unused]] const WinSize & winsize) -> ISshSubsystemHandler * {
            auto *exec = new SshSubsystemExec(command);
            exec->set_fork_mode(false);
            return exec;
        });
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(*test_server, client));
    SshChannel channel;
    ASSERT_TRUE(client.make_channel_session(channel).has_value());

    // sent at once when the child ends, to a client that does not read yet: far more than its window
    ASSERT_TRUE(channel.request_exec("head -c 262144 /dev/zero").has_value());
    std::this_thread::sleep_for(std::chrono::seconds(1));
    const std::string output = read_until_closed(channel);

    EXPECT_EQ(output.size(), 256u * 1024);
    EXPECT_TRUE(output == std::string(256 * 1024, 0));
}

TEST_F(TestSshServer, test_exec_output_streams_without_waiting_the_poll_timeout)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "the command reads /dev/zero";

    auto test_server = make_test_server("test-ssh-server-exec-stream");
    ASSERT_NE(test_server, nullptr);
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(*test_server, client));
    SshChannel channel;
    ASSERT_TRUE(client.make_channel_session(channel).has_value());

    Stopwatch stopwatch;
    ASSERT_TRUE(channel.request_exec("head -c 8388608 /dev/zero").has_value());
    const std::string output = read_until_closed(channel);
    const Duration elapsed = stopwatch.time();

    EXPECT_EQ(output.size(), 8u * 1024 * 1024);
    if constexpr (build::is_run_with_sanitizer == false)
    {
        EXPECT_LT(elapsed, Duration(time::sec(2)));
    }
}

TEST_F(TestSshServer, test_pty_output_larger_than_the_window)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "the pty shell is /bin/sh";

    SshServerHelper test_server("test-ssh-server-pty-window");
    test_server.handler.set_shell_handler_callback(
        []([[maybe_unused]] SshSession *session,
           [[maybe_unused]] SshChannel *channel,
           [[maybe_unused]] bool has_pty,
           [[maybe_unused]] const WinSize & winsize) -> ISshSubsystemHandler * {
            auto *pty = new SshSubsystemPty();
            pty->set_shell("/bin/sh");
            // the shell outlives its output
            pty->set_args({"-c", "seq 1 15000; sleep 1"});
            return pty;
        });
    ASSERT_TRUE(test_server.start());
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(test_server, client));
    SshChannel channel;
    ASSERT_TRUE(client.make_channel_session(channel).has_value());
    ASSERT_TRUE(channel.request_pty().has_value());
    ASSERT_TRUE(channel.request_shell().has_value());

    std::string expected;
    for (int i = 1; i <= 15000; ++i)
        expected += std::to_string(i) + "\r\n";

    // the server reads the pty 4 KiB per 100 ms poll: in 3 s the output outgrows a window nobody reads
    std::this_thread::sleep_for(std::chrono::seconds(3));
    const std::string output = read_until_closed(channel);

    EXPECT_EQ(output.size(), expected.size());
    EXPECT_TRUE(output == expected);
}

TEST_F(TestSshServer, test_pty_output_left_at_shell_exit_reaches_the_client)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "the pty shell is /bin/sh";

    SshServerHelper test_server("test-ssh-server-pty-exit");
    test_server.handler.set_shell_handler_callback(
        []([[maybe_unused]] SshSession *session,
           [[maybe_unused]] SshChannel *channel,
           [[maybe_unused]] bool has_pty,
           [[maybe_unused]] const WinSize & winsize) -> ISshSubsystemHandler * {
            auto *pty = new SshSubsystemPty();
            pty->set_shell("/bin/sh");
            pty->set_args({"-c", "seq 1 15000"});
            return pty;
        });
    ASSERT_TRUE(test_server.start());
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(test_server, client));
    SshChannel channel;
    ASSERT_TRUE(client.make_channel_session(channel).has_value());
    ASSERT_TRUE(channel.request_pty().has_value());
    ASSERT_TRUE(channel.request_shell().has_value());

    std::string expected;
    for (int i = 1; i <= 15000; ++i)
        expected += std::to_string(i) + "\r\n";

    // the shell exits with its last lines still in the pty
    const std::string output = read_until_closed(channel);

    EXPECT_EQ(output.size(), expected.size());
    EXPECT_TRUE(output == expected);
}

TEST_F(TestSshServer, test_pty_eof_follows_the_input_the_pty_has_not_taken_yet)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "the pty shell is /bin/sh";

    SshServerHelper test_server("test-ssh-server-pty-pending-eof");
    test_server.handler.set_shell_handler_callback(
        []([[maybe_unused]] SshSession *session,
           [[maybe_unused]] SshChannel *channel,
           [[maybe_unused]] bool has_pty,
           [[maybe_unused]] const WinSize & winsize) -> ISshSubsystemHandler * {
            auto *pty = new SshSubsystemPty();
            pty->set_shell("/bin/sh");
            pty->set_args({"-c", "stty -echo; wc -c"});
            return pty;
        });
    ASSERT_TRUE(test_server.start());

    SshSession client;
    ASSERT_TRUE(connect_to_test_server(test_server, client));
    SshChannel channel;
    ASSERT_TRUE(client.make_channel_session(channel).has_value());
    ASSERT_TRUE(channel.request_pty().has_value());
    ASSERT_TRUE(channel.request_shell().has_value());

    std::string input;
    for (int line = 0; line < 2000; ++line)
        input += std::string(99, 'x') + "\n";

    // far more than the pty buffers: the server keeps the rest pending when the eof arrives
    ASSERT_EQ(channel.write(ArrCharView(input.data(), input.size())), (int)input.size());
    ASSERT_TRUE(channel.send_eof().has_value());
    const std::string output = read_until_closed(channel);

    // what was echoed before stty ran varies: the count is the last line
    EXPECT_TRUE(output.ends_with("200000\r\n")) << output.substr(output.size() > 64 ? output.size() - 64 : 0);
}

TEST_F(TestSshServer, test_pty_shell_runs_input_sent_before_eof)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "the pty shell is /bin/sh";

    SshServerHelper test_server("test-ssh-server-pty-eof");
    test_server.handler.set_shell_handler_callback(
        []([[maybe_unused]] SshSession *session,
           [[maybe_unused]] SshChannel *channel,
           [[maybe_unused]] bool has_pty,
           [[maybe_unused]] const WinSize & winsize) -> ISshSubsystemHandler * {
            auto *pty = new SshSubsystemPty();
            pty->set_shell("/bin/sh");
            return pty;
        });
    ASSERT_TRUE(test_server.start());
    SshSession client;
    ASSERT_TRUE(connect_to_test_server(test_server, client));
    SshChannel channel;
    ASSERT_TRUE(client.make_channel_session(channel).has_value());
    ASSERT_TRUE(channel.request_pty().has_value());
    ASSERT_TRUE(channel.request_shell().has_value());

    // the eof follows the script at once: the shell must still run its last commands
    const std::string script = "sleep 1\nexit 5\n";
    ASSERT_EQ(channel.write(ArrCharView(script.data(), script.size())), (int)script.size());
    ASSERT_TRUE(channel.send_eof().has_value());
    ArrChar chunk;
    chunk.reserve(4096);
    while (channel.read_timeout(chunk, 5000) > 0)
        ;

    EXPECT_EQ(channel.exit_status(), 5);
}

} // namespace test
