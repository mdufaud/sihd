#include <gtest/gtest.h>

#include <sihd/ssh/SshSession.hpp>
#include <sihd/ssh/SshShell.hpp>
#include <sihd/sys/console.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/Logger.hpp>

namespace test
{
SIHD_LOGGER;
using namespace sihd::ssh;
using namespace sihd::util;

namespace
{
constexpr int ssh_log_protocol = 2;
}

class TestSshShell: public ::testing::Test
{
    protected:
        TestSshShell() { LoggerManager::stream(); }

        virtual ~TestSshShell() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}
};

TEST_F(TestSshShell, test_sshshell_interactive)
{
    // requires an interactive terminal, a running SSH server on localhost:22 and valid key auth
    if (sihd::sys::console::is_interactive() == false)
        GTEST_SKIP_("requires interaction");
    if (sihd::sys::os::is_run_by_valgrind())
        GTEST_SKIP_("no valgrind");

    std::string user = getenv("USER");
    SshSession session;

    if (session.fast_connect({.user = user, .host = "localhost", .port = 22, .accept_unknown_host = true}).has_value()
        == false)
        GTEST_SKIP_("no SSH server on localhost:22");
    if (session.auth_key_auto().success() == false)
        GTEST_SKIP_("SSH key authentication failed");
    SIHD_UNEXPECTED_LOG(session.set_verbosity(ssh_log_protocol));

    SshShell shell = session.make_shell();
    ASSERT_TRUE(shell.open(true).has_value());
    SIHD_COUT("=========================================================\n");
    SIHD_LOG(debug, "Shell opened: type 'exit' to exit session");
    SIHD_COUT("=========================================================\n");
    ASSERT_TRUE(shell.read_loop());
}
} // namespace test
