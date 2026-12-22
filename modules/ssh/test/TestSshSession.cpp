#include <chrono>

#include <gtest/gtest.h>

#include <sihd/ssh/SshChannel.hpp>
#include <sihd/ssh/SshSession.hpp>
#include <sihd/sys/File.hpp>
#include <sihd/sys/LineReader.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/ansi.hpp>
#include <sihd/util/build.hpp>

#include "ssh_test_helpers.hpp"

namespace test
{
SIHD_NEW_LOGGER("test");
using namespace sihd::util;
using namespace sihd::sys;
using namespace sihd::ssh;

class TestSshSession: public ::testing::Test
{
    protected:
        TestSshSession() { LoggerManager::stream(); }

        virtual ~TestSshSession() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}
};

TEST_F(TestSshSession, test_sshsession_connect)
{
    auto test_server = make_test_server("test-sshsession-connect");
    ASSERT_NE(test_server, nullptr);

    SshSession session;
    EXPECT_TRUE(session.new_session().has_value());
    EXPECT_TRUE(session.set_user("testuser").has_value());
    EXPECT_TRUE(session.set_host("127.0.0.1").has_value());
    EXPECT_TRUE(session.set_port(test_server->port).has_value());
    GTEST_ASSERT_EQ(session.connect().has_value(), true);
    EXPECT_TRUE(session.connected());

    auto auth = session.auth_password("testpass");
    EXPECT_TRUE(auth.success());

    session.disconnect();
}

TEST_F(TestSshSession, test_sshsession_refuses_an_unknown_host)
{
    auto test_server = make_test_server("test-sshsession-unknown-host");
    ASSERT_NE(test_server, nullptr);
    SshSession session;

    const auto connected = session.fast_connect(
        {.user = "testuser", .host = "127.0.0.1", .port = test_server->port, .process_config = false});

    ASSERT_FALSE(connected.has_value());
    EXPECT_EQ(connected.error().code, ErrorCode::permission_denied);
}

TEST_F(TestSshSession, test_sshsession_checks_the_host_against_known_hosts)
{
    auto test_server = make_test_server("test-sshsession-known-hosts");
    ASSERT_NE(test_server, nullptr);
    TmpDir ssh_dir;
    ASSERT_TRUE(ssh_dir);
    const auto connect = [&](SshSession & session) {
        ASSERT_TRUE(session.new_session().has_value());
        ASSERT_TRUE(session.set_process_config(false).has_value());
        ASSERT_TRUE(session.set_ssh_dir(ssh_dir.path()).has_value());
        ASSERT_TRUE(session.set_user("testuser").has_value());
        ASSERT_TRUE(session.set_host("127.0.0.1").has_value());
        ASSERT_TRUE(session.set_port(test_server->port).has_value());
        ASSERT_TRUE(session.connect().has_value());
    };

    SshSession first;
    ASSERT_NO_FATAL_FAILURE(connect(first));
    EXPECT_FALSE(first.check_hostkey().has_value());
    ASSERT_TRUE(first.update_known_hosts().has_value());
    ASSERT_TRUE(fs::is_file(fs::combine(ssh_dir.path(), "known_hosts")));

    SshSession second;
    ASSERT_NO_FATAL_FAILURE(connect(second));
    EXPECT_TRUE(second.check_hostkey().has_value());

    SshKey other_key;
    ASSERT_TRUE(other_key.generate(KeyType::Rsa, 2048).has_value());
    ASSERT_TRUE(fs::write(fs::combine(ssh_dir.path(), "known_hosts"),
                          fmt::format("[127.0.0.1]:{} ssh-rsa {}\n", test_server->port, other_key.base64()))
                    .has_value());

    SshSession changed;
    ASSERT_NO_FATAL_FAILURE(connect(changed));
    changed.set_accept_unknown_host(true);
    EXPECT_FALSE(changed.check_hostkey().has_value());

    ASSERT_TRUE(fs::remove_file(fs::combine(ssh_dir.path(), "known_hosts")).has_value());
    SshSession accepted;
    ASSERT_NO_FATAL_FAILURE(connect(accepted));
    accepted.set_accept_unknown_host(true);
    EXPECT_TRUE(accepted.check_hostkey().has_value());
}

TEST_F(TestSshSession, test_sshsession_channel_outlives_its_session)
{
    auto test_server = make_test_server("test-sshsession-outlived");
    ASSERT_NE(test_server, nullptr);
    SshSession session;
    ASSERT_TRUE(connect_to_test_server(*test_server, session));
    SshChannel channel;
    ASSERT_TRUE(session.make_channel_session(channel).has_value());

    ASSERT_TRUE(session.new_session().has_value());

    EXPECT_FALSE(channel.is_open());
}

TEST_F(TestSshSession, test_sshsession_auth_key)
{
    SshKey client_pubkey;
    ASSERT_TRUE(client_pubkey.import_pubkey_file(CLIENT_PUBKEY_PATH).has_value());
    std::string pubkey_base64 = client_pubkey.base64();
    ASSERT_FALSE(pubkey_base64.empty());

    auto test_server = make_test_server("test-sshsession-auth-key");
    ASSERT_NE(test_server, nullptr);

    test_server->handler.add_allowed_pubkey("testuser", pubkey_base64);

    int port = test_server->port;
    ASSERT_GT(port, 0);

    SshSession session;
    ASSERT_TRUE(session
                    .fast_connect({.user = "testuser",
                                   .host = "127.0.0.1",
                                   .port = port,
                                   .process_config = false,
                                   .accept_unknown_host = true})
                    .has_value());
    EXPECT_TRUE(session.connected());

    auto auth = session.auth_key_file(CLIENT_KEY_PATH);
    SIHD_LOG(info, "Auth status: {}", auth.str());
    EXPECT_TRUE(auth.success());

    session.disconnect();
}

// A connect to an unresponsive host must not hang: the default timeout bounds the attempt.
// 192.0.2.1 is RFC 5737 TEST-NET-1, guaranteed non-routable, so connect returns false quickly
TEST_F(TestSshSession, test_sshsession_connect_timeout)
{
    SshSession session;
    ASSERT_TRUE(session.new_session().has_value());
    ASSERT_TRUE(session.set_user("testuser").has_value());

    const auto start = std::chrono::steady_clock::now();
    const bool connected = session
                               .fast_connect({.user = "testuser",
                                              .host = "192.0.2.1",
                                              .port = 22,
                                              .process_config = false,
                                              .timeout_sec = 1})
                               .has_value();
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_FALSE(connected);
    EXPECT_LT(std::chrono::duration_cast<std::chrono::seconds>(elapsed).count(), 5);
}

// Regression: process_config must control whether libssh parses ssh_config - a broken
// ProxyCommand breaks the connection only when config processing is enabled
TEST_F(TestSshSession, test_sshsession_process_config_ignores_proxy)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "libssh has no ProxyCommand on windows";

    auto test_server = make_test_server("test-sshsession-process-config");
    ASSERT_NE(test_server, nullptr);

    TmpDir ssh_dir;
    ASSERT_TRUE(static_cast<bool>(ssh_dir));
    std::string config_path = fs::combine(ssh_dir.path(), "config");
    ASSERT_TRUE(fs::write(config_path, "Host *\n    ProxyCommand /bin/false\n"));

    // Config processed (libssh default): ProxyCommand /bin/false breaks connect
    {
        SshSession session;
        ASSERT_TRUE(session.new_session().has_value());
        ASSERT_TRUE(session.set_ssh_dir(ssh_dir.path()).has_value());
        ASSERT_TRUE(session.set_user("testuser").has_value());
        ASSERT_TRUE(session.set_host("127.0.0.1").has_value());
        ASSERT_TRUE(session.set_port(test_server->port).has_value());
        EXPECT_FALSE(session.connect().has_value());
    }

    // Config processing disabled: ProxyCommand ignored, connect succeeds
    {
        SshSession session;
        ASSERT_TRUE(session.new_session().has_value());
        ASSERT_TRUE(session.set_ssh_dir(ssh_dir.path()).has_value());
        ASSERT_TRUE(session.set_user("testuser").has_value());
        ASSERT_TRUE(session.set_host("127.0.0.1").has_value());
        ASSERT_TRUE(session.set_port(test_server->port).has_value());
        ASSERT_TRUE(session.set_process_config(false).has_value());
        EXPECT_TRUE(session.connect().has_value());
    }
}
} // namespace test
