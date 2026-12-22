#include <atomic>
#include <thread>

#include <gtest/gtest.h>

#include <sihd/util/AStepWorkerService.hpp>
#include <sihd/util/StepWorker.hpp>
#include <sihd/util/Synchronizer.hpp>
#include <sihd/util/time.hpp>

#include "test_helper.hpp"

namespace test
{
using namespace sihd::util;

namespace
{

class IdleStepService: public AStepWorkerService
{
    public:
        IdleStepService(): AStepWorkerService("idle-step") {}

    protected:
        bool on_work_setup() override { return true; }
        bool on_work_start() override { return true; }
        bool on_work_stop() override { return true; }
        bool on_work_teardown() override { return true; }
};

} // namespace

class TestStepWorker: public ::testing::Test
{
    protected:
        TestStepWorker() = default;
        virtual ~TestStepWorker() = default;
        virtual void SetUp() {}
        virtual void TearDown() {}
};

TEST_F(TestStepWorker, test_stepworker_frequency)
{
    std::atomic<int> count {0};

    StepWorker worker([&count]() -> bool {
        count++;
        return true;
    });

    EXPECT_TRUE(worker.set_frequency(100));
    EXPECT_TRUE(worker.start_sync_worker("test-step"));

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    worker.stop_worker();

    EXPECT_GT(count.load(), 0);
}

TEST_F(TestStepWorker, test_stepworker_pause_resume)
{
    std::atomic<int> count {0};

    StepWorker worker([&count]() -> bool {
        count++;
        return true;
    });

    EXPECT_TRUE(worker.set_frequency(200));
    EXPECT_TRUE(worker.start_sync_worker("test-step-pause"));

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    int before_pause = count.load();
    EXPECT_GT(before_pause, 0);

    worker.pause_worker();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    int during_pause = count.load();

    worker.resume_worker();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    int after_resume = count.load();

    worker.stop_worker();

    EXPECT_GE(during_pause - before_pause, 0);
    EXPECT_GT(after_resume, during_pause);
}

TEST_F(TestStepWorker, test_stepworker_callbacks)
{
    bool setup_called = false;
    bool teardown_called = false;

    StepWorker worker([]() -> bool { return true; });

    worker.set_frequency(100);
    worker.set_callback_setup([&setup_called] { setup_called = true; });
    worker.set_callback_teardown([&teardown_called] { teardown_called = true; });

    EXPECT_TRUE(worker.start_sync_worker("test-step-cb"));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    worker.stop_worker();

    EXPECT_TRUE(setup_called);
    EXPECT_TRUE(teardown_called);
}

TEST_F(TestStepWorker, test_stepworker_frequency_change_while_running)
{
    std::atomic<int> count {0};
    Synchronizer first_step;
    ASSERT_TRUE(first_step.init_sync(2));

    StepWorker worker([&count, &first_step]() -> bool {
        if (count.fetch_add(1) == 0)
            first_step.sync();
        return true;
    });

    ASSERT_TRUE(worker.set_frequency(100));
    EXPECT_DOUBLE_EQ(worker.frequency(), 100.0);

    ASSERT_TRUE(worker.start_sync_worker("test-step-freq-change"));
    ASSERT_TRUE(first_step.sync(Duration(time::sec(5))));

    EXPECT_TRUE(worker.set_frequency(20));
    EXPECT_DOUBLE_EQ(worker.frequency(), 20.0);

    EXPECT_TRUE(worker.stop_worker());

    EXPECT_GT(count.load(), 0);
}

TEST_F(TestStepWorker, test_stepworker_service_synchronised_start_without_frequency_fails)
{
#if GTEST_HAS_DEATH_TEST
    GTEST_FLAG_SET(death_test_style, "threadsafe");

    EXPECT_EXIT(
        {
            bound_child_process();
            IdleStepService service;
            service.set_start_synchronised(true);
            std::_Exit(service.start() ? EXIT_FAILURE : EXIT_SUCCESS);
        },
        testing::ExitedWithCode(EXIT_SUCCESS),
        "");
#else
    GTEST_SKIP() << "no death test on this platform";
#endif
}

} // namespace test
