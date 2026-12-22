#include <windows.h>

#include <chrono>
#include <future>
#include <memory>
#include <thread>

#include <gtest/gtest.h>

#include <sihd/sys/Pty.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/Logger.hpp>

namespace test
{
using namespace sihd::util;
using namespace sihd::sys;

class TestPtyWindows: public ::testing::Test
{
    protected:
        TestPtyWindows() { LoggerManager::stream(); }

        virtual ~TestPtyWindows() { LoggerManager::clear_loggers(); }

        virtual void SetUp()
        {
            if (!Pty::is_supported())
                GTEST_SKIP() << "ConPTY not available";
        }

        static DWORD handle_count()
        {
            DWORD count = 0;
            GetProcessHandleCount(GetCurrentProcess(), &count);
            return count;
        }
};

TEST_F(TestPtyWindows, test_destroy_with_unread_output_returns)
{
    auto pty = Pty::create();
    ASSERT_NE(pty.get(), nullptr);
    pty->set_args(
        {"/c", "for /L %i in (1,1,500) do @echo aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"});
    ASSERT_TRUE(pty->spawn());
    ASSERT_EQ(pty->wait(), 0);
    std::promise<void> destroyed;
    std::future<void> destruction = destroyed.get_future();

    // detached: a blocked destructor must fail the test, not hang it
    std::thread([pty = std::move(pty), destroyed = std::move(destroyed)]() mutable {
        pty.reset();
        destroyed.set_value();
    }).detach();

    EXPECT_EQ(destruction.wait_for(std::chrono::seconds(10)), std::future_status::ready);
}

TEST_F(TestPtyWindows, test_failed_spawn_does_not_leak_handles)
{
    if (os::is_run_by_wine())
        GTEST_SKIP() << "wine does not count process handles";
    auto pty = Pty::create();
    ASSERT_NE(pty.get(), nullptr);
    pty->set_shell("sihd_missing_program.exe");
    ASSERT_FALSE(pty->spawn());

    const DWORD handles_after_first_failure = handle_count();
    for (int attempt = 0; attempt < 10; ++attempt)
    {
        ASSERT_FALSE(pty->spawn());
    }

    EXPECT_EQ(handle_count(), handles_after_first_failure);
}

TEST_F(TestPtyWindows, test_read_fd_is_not_standard_output)
{
    auto pty = Pty::create();
    ASSERT_NE(pty.get(), nullptr);
    pty->set_args({"/c", "exit"});
    ASSERT_TRUE(pty->spawn());

    // 1 is the descriptor of stdout: a caller would read or watch its own output
    EXPECT_NE(pty->read_fd(), 1);

    EXPECT_EQ(pty->wait(), 0);
}

} // namespace test
