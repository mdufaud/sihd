#include <atomic>

#include <gtest/gtest.h>

#include <sihd/util/Logger.hpp>
#include <sihd/util/Runnable.hpp>
#include <sihd/util/StepWorker.hpp>
#include <sihd/util/Worker.hpp>

#include "test_helper.hpp"
#include "wait/wait_for.hpp"

namespace test
{
SIHD_LOGGER;
using namespace sihd::util;
class TestWorker: public ::testing::Test
{
    protected:
        TestWorker() { LoggerManager::stream(); }

        virtual ~TestWorker() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}
};

TEST_F(TestWorker, test_worker_simple)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";
    int ran = 0;
    Runnable runnable([&]() -> bool {
        ++ran;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return true;
    });
    Worker worker(&runnable);
    EXPECT_TRUE(worker.start_sync_worker("worker-thread"));
    EXPECT_TRUE(worker.stop_worker());
    EXPECT_EQ(ran, 1);
    EXPECT_TRUE(worker.start_sync_worker("worker-thread"));
    EXPECT_TRUE(worker.stop_worker());
    EXPECT_EQ(ran, 2);
}

TEST_F(TestWorker, test_worker_repeated_sync_start)
{
    Worker worker([] { return true; });
    EXPECT_TRUE(worker.start_sync_worker("repeat-worker"));
    EXPECT_TRUE(worker.start_sync_worker("repeat-worker"));
    EXPECT_TRUE(worker.stop_worker());
}

TEST_F(TestWorker, test_stepworker_multiple)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";
    int ran = 0;
    Runnable runnable([&]() -> bool {
        ++ran;
        return true;
    });
    StepWorker worker(&runnable);
    EXPECT_TRUE(worker.set_frequency(500));
    EXPECT_TRUE(worker.start_sync_worker("stepworker-thread"));
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    EXPECT_TRUE(worker.stop_worker());
    int really_ran = ran;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));

    EXPECT_GE(really_ran, 2);
    EXPECT_EQ(ran, really_ran);
}

TEST_F(TestWorker, test_stepworker_once)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";
    int ran = 0;
    Runnable runnable([&]() -> bool {
        ++ran;
        return true;
    });
    StepWorker worker(&runnable);
    EXPECT_TRUE(worker.set_frequency(0.1));
    EXPECT_TRUE(worker.start_sync_worker("stepworker-thread"));
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_TRUE(worker.stop_worker());
    EXPECT_EQ(ran, 1);
}

class HookedWorker: public Worker
{
    public:
        HookedWorker(): Worker([this] { return this->run(); }) {}

        bool on_worker_start() override
        {
            started_hook = true;
            return Worker::on_worker_start();
        }

        bool on_worker_stop() override
        {
            stopped_hook = true;
            return Worker::on_worker_stop();
        }

        bool run() override
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return true;
        }

        bool started_hook = false;
        bool stopped_hook = false;
};

TEST_F(TestWorker, test_worker_hooks)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";

    HookedWorker worker;
    EXPECT_FALSE(worker.started_hook);
    EXPECT_FALSE(worker.stopped_hook);

    EXPECT_TRUE(worker.start_sync_worker("hooked-worker"));
    EXPECT_TRUE(worker.started_hook);

    EXPECT_TRUE(worker.stop_worker());
    EXPECT_TRUE(worker.stopped_hook);
}

TEST_F(TestWorker, test_worker_state_transitions)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";

    Worker worker([] { return true; });

    EXPECT_FALSE(worker.is_worker_started());
    EXPECT_FALSE(worker.is_worker_running());

    EXPECT_TRUE(worker.start_sync_worker("state-worker"));
    EXPECT_TRUE(worker.is_worker_started());

    EXPECT_TRUE(worker.stop_worker());
    EXPECT_FALSE(worker.is_worker_started());
    EXPECT_FALSE(worker.is_worker_running());
}

class BlockingWorker: public Worker
{
    public:
        BlockingWorker(): Worker([this] { return this->run(); }) {}

        bool run() override
        {
            running = true;
            while (stop_requested == false)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return true;
        }

        std::atomic<bool> running {false};
        std::atomic<bool> stop_requested {false};
};

TEST_F(TestWorker, test_worker_stop_while_running)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";

    BlockingWorker worker;
    EXPECT_TRUE(worker.start_sync_worker("blocking-worker"));
    EXPECT_TRUE(wait_for([&] { return worker.running.load(); }));
    EXPECT_TRUE(worker.is_worker_running());

    worker.stop_requested = true;
    EXPECT_TRUE(worker.stop_worker());
    EXPECT_FALSE(worker.is_worker_running());
    EXPECT_FALSE(worker.is_worker_started());
}

TEST_F(TestWorker, test_worker_set_method_refused_while_started)
{
    BlockingWorker worker;
    EXPECT_TRUE(worker.start_sync_worker("set-method-worker"));
    EXPECT_TRUE(wait_for([&] { return worker.running.load(); }));

    EXPECT_THROW(worker.set_method([] { return false; }), std::logic_error);
    EXPECT_THROW(worker.set_runnable(nullptr), std::logic_error);

    worker.stop_requested = true;
    EXPECT_TRUE(worker.stop_worker());

    EXPECT_NO_THROW(worker.set_method([] { return true; }));
}
TEST_F(TestWorker, test_worker_refuses_to_stop_from_its_own_thread)
{
    Worker worker;
    Synchronizer refused(2);
    worker.set_method([&] {
        EXPECT_THROW(worker.stop_worker(), std::logic_error);
        refused.sync();
        return true;
    });
    ASSERT_TRUE(worker.start_sync_worker("self-stop"));

    refused.sync();

    EXPECT_TRUE(worker.stop_worker());
}

} // namespace test
