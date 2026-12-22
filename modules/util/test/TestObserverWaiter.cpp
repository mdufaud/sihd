#include <array>
#include <atomic>
#include <thread>

#include <gtest/gtest.h>

#include <sihd/util/Logger.hpp>
#include <sihd/util/Observable.hpp>
#include <sihd/util/ObserverWaiter.hpp>
#include <sihd/util/Waitable.hpp>

namespace test
{

SIHD_NEW_LOGGER("test");
using namespace sihd::util;

struct SimpleSource: public Observable<SimpleSource>
{
        void notify() { this->notify_observers(this); }
};

class TestObserverWaiter: public ::testing::Test
{
    protected:
        TestObserverWaiter() { LoggerManager::stream(); }
        virtual ~TestObserverWaiter() { LoggerManager::clear_loggers(); }
        virtual void SetUp() {}
        virtual void TearDown() {}
};

TEST_F(TestObserverWaiter, test_observer_waiter_wait)
{
    SimpleSource src;
    ObserverWaiter<SimpleSource> waiter(&src);

    std::thread worker([&src] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        src.notify();
    });

    waiter.wait(1);
    worker.join();

    EXPECT_EQ(waiter.notifications(), 1u);
    EXPECT_EQ(waiter.observing(), &src);
}

TEST_F(TestObserverWaiter, test_observer_waiter_previous_notification)
{
    SimpleSource src;
    ObserverWaiter<SimpleSource> waiter(&src);
    src.notify();
    waiter.prev_wait();
    EXPECT_EQ(waiter.notifications(), 1u);
}

TEST_F(TestObserverWaiter, test_observer_waiter_wait_for_timeout)
{
    SimpleSource src;
    ObserverWaiter<SimpleSource> waiter(&src);

    const bool triggered = waiter.wait_for(std::chrono::milliseconds(20), 1);

    EXPECT_FALSE(triggered);
    EXPECT_EQ(waiter.notifications(), 0u);
}

TEST_F(TestObserverWaiter, test_observer_waiter_wait_multiple)
{
    SimpleSource src;
    ObserverWaiter<SimpleSource> waiter(&src);

    constexpr int target = 5;
    std::thread worker([&src] {
        for (int i = 0; i < target; ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            src.notify();
        }
    });

    waiter.wait(target);
    worker.join();

    EXPECT_EQ(waiter.notifications(), static_cast<uint32_t>(target));
}

TEST_F(TestObserverWaiter, test_observer_waiter_clear)
{
    SimpleSource src;
    ObserverWaiter<SimpleSource> waiter(&src);

    src.notify();
    waiter.wait_nb(1);

    waiter.clear();

    EXPECT_EQ(waiter.observing(), nullptr);
    EXPECT_EQ(waiter.notifications(), 0u);

    src.notify();
    EXPECT_EQ(waiter.notifications(), 0u);
}

TEST_F(TestObserverWaiter, test_observer_waiter_observe_new)
{
    SimpleSource src1;
    SimpleSource src2;
    ObserverWaiter<SimpleSource> waiter(&src1);

    src1.notify();
    waiter.wait_nb(1);
    EXPECT_EQ(waiter.notifications(), 1u);

    waiter.observe(&src2);
    EXPECT_EQ(waiter.observing(), &src2);
    EXPECT_EQ(waiter.notifications(), 0u);

    std::thread worker([&src2] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        src2.notify();
    });
    waiter.wait(1);
    worker.join();

    EXPECT_EQ(waiter.notifications(), 1u);
    src1.notify();
    EXPECT_EQ(waiter.notifications(), 1u);
}

TEST_F(TestObserverWaiter, test_observer_waiter_one_notification_wakes_the_satisfied_thread)
{
    SimpleSource src;
    ObserverWaiter<SimpleSource> waiter(&src);
    Waitable waitable;
    bool satisfied = false;
    std::array<std::thread, 4> unsatisfied_threads;
    for (std::thread & thread : unsatisfied_threads)
        thread = std::thread([&] { waiter.wait_for_nb(std::chrono::seconds(5), 100); });
    std::thread satisfied_thread([&] {
        waiter.wait_for_nb(std::chrono::seconds(5), 1);
        {
            auto guard = waitable.guard();
            satisfied = true;
        }
        waitable.notify_all();
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    src.notify();
    const bool woken = waitable.wait_for(std::chrono::seconds(1), [&] { return satisfied; });

    EXPECT_TRUE(woken);
    waiter.clear();
    satisfied_thread.join();
    for (std::thread & thread : unsatisfied_threads)
        thread.join();
}

} // namespace test
