#include <unistd.h>

#include <array>
#include <cerrno>
#include <csignal>

#include <gtest/gtest.h>

#include <sihd/sys/BrokenPipeGuard.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>

namespace test
{
using namespace sihd::util;
using namespace sihd::sys;

class TestBrokenPipeGuard: public ::testing::Test
{
    protected:
        TestBrokenPipeGuard() { LoggerManager::stream(); }

        virtual ~TestBrokenPipeGuard() { LoggerManager::clear_loggers(); }
};

TEST_F(TestBrokenPipeGuard, test_brokenpipeguard_write_to_closed_peer)
{
    if constexpr (build::is_emscripten)
        GTEST_SKIP() << "an emscripten pipe accepts writes without a reader";

    const auto previous = std::signal(SIGPIPE, SIG_DFL);
    ASSERT_NE(previous, SIG_ERR);
    Defer restore_signal([previous] { std::signal(SIGPIPE, previous); });
    std::array<int, 2> fds;
    ASSERT_EQ(::pipe(fds.data()), 0);
    Defer close_writer([&fds] { ::close(fds[1]); });
    ::close(fds[0]);

    ssize_t written = 0;
    int write_errno = 0;
    {
        const BrokenPipeGuard guard;
        written = ::write(fds[1], "x", 1);
        write_errno = errno;
    }

    EXPECT_EQ(written, -1);
    EXPECT_EQ(write_errno, EPIPE);
}

} // namespace test
