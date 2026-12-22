#include <atomic>

#include <gtest/gtest.h>

#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Scheduler.hpp>
#include <sihd/util/Waitable.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/profiling.hpp>
#include <sihd/util/time.hpp>

#include "clock/clock_helper.hpp"
#include "test_helper.hpp"

namespace test
{
SIHD_LOGGER;
using namespace sihd::util;
using namespace std::chrono;

namespace
{

struct TaskDestruction
{
        Waitable waitable;
        bool destroying = false;
        bool task_added = false;
        bool finished = false;
        bool added_while_destroying = false;
};

class TaskAddingOnDestroy: public Task
{
    public:
        explicit TaskAddingOnDestroy(TaskDestruction & destruction):
            Task([] { return true; }),
            _destruction(destruction)
        {
        }

        ~TaskAddingOnDestroy() override
        {
            {
                auto guard = _destruction.waitable.guard();
                _destruction.destroying = true;
            }
            _destruction.waitable.notify_all();
            const bool added = _destruction.waitable.wait_for(std::chrono::seconds(1),
                                                              [this] { return _destruction.task_added; });
            {
                auto guard = _destruction.waitable.guard();
                _destruction.added_while_destroying = added;
                _destruction.finished = true;
            }
            _destruction.waitable.notify_all();
        }

    private:
        TaskDestruction & _destruction;
};

} // namespace

class TestScheduler: public ::testing::Test
{
    protected:
        TestScheduler() { LoggerManager::stream(); }

        virtual ~TestScheduler() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}
};

TEST_F(TestScheduler, test_sched_order)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";
    Scheduler sched("sched");

    Timestamp task_first(0);
    Timestamp task_second(0);
    Timestamp task_third(0);

#if defined(__SIHD_EMSCRIPTEN__)
    // emscripten thread-wake granularity is coarse: space tasks in milliseconds
    // so their execution timestamps stay distinct instead of tying
    const auto step = std::chrono::milliseconds(10);
    const auto wait = std::chrono::milliseconds(100);
#else
    const auto step = std::chrono::microseconds(100);
    const auto wait = std::chrono::milliseconds(50);
#endif

    sched.add_task(new Task(
        [&] {
            task_second = sched.now();
            return true;
        },
        {.run_in = step * 2}));

    sched.add_task(new Task(
        [&] {
            task_third = sched.now();
            return true;
        },
        {.run_in = step * 3}));

    sched.add_task(new Task(
        [&] {
            task_first = sched.now();
            return true;
        },
        {.run_in = step}));

    sched.set_start_synchronised(true);
    sched.start();

    std::this_thread::sleep_for(wait);

    sched.stop();

    EXPECT_LT(task_first, task_second);
    EXPECT_LT(task_second, task_third);
}

TEST_F(TestScheduler, test_sched_stop)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";
    Scheduler sched("sched");

    Waitable waitable;
    bool first_ran = false;
    bool second_ran = false;

    sched.add_task(new Task(
        [&]() -> bool {
            SIHD_TRACE("Should run once");
            {
                auto lock = waitable.guard();
                first_ran = true;
            }
            waitable.notify_all();
            return true;
        },
        {.run_in = Duration(time::milli(10))}));
    sched.add_task(new Task(
        [&]() -> bool {
            SIHD_TRACE("Should not run");
            {
                auto lock = waitable.guard();
                second_ran = true;
            }
            waitable.notify_all();
            return true;
        },
        {.run_in = Duration(time::milli(70))}));

    sched.set_start_synchronised(true);
    sched.start();

    ASSERT_TRUE(waitable.wait_for(Duration(time::milli(100)), [&] { return first_ran; }));
    sched.stop();

    EXPECT_FALSE(waitable.wait_for(Duration(time::milli(100)), [&] { return second_ran; }));
}

TEST_F(TestScheduler, test_sched_pause)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";
    constexpr time_t should_run_every_ms = 15;
    constexpr time_t sleep_ms = should_run_every_ms + 15;

    Scheduler sched("sched");

    std::atomic<int> lambda_ran {0};
    sched.add_task(new Task(
        [&lambda_ran]() -> bool {
            ++lambda_ran;
            return true;
        },
        {.reschedule_time = Duration(time::ms(should_run_every_ms))}));
    sched.set_start_synchronised(true);
    sched.start();
    SIHD_LOG(debug, "Started scheduler");
    std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));

    SIHD_LOG(debug, "Pausing scheduler");
    sched.pause();
    SIHD_LOG(debug, "Paused scheduler");
    EXPECT_GE(lambda_ran, (sleep_ms / should_run_every_ms));
    std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));

    EXPECT_GE(lambda_ran, (sleep_ms / should_run_every_ms));
    SIHD_LOG(debug, "Resuming scheduler");
    sched.resume();
    SIHD_LOG(debug, "Resumed scheduler");
    std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));

    SIHD_LOG(debug, "Pausing scheduler");
    sched.pause();
    SIHD_LOG(debug, "Paused scheduler");
    EXPECT_GE(lambda_ran, ((2 * sleep_ms) / should_run_every_ms));
    std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));

    EXPECT_GE(lambda_ran, ((2 * sleep_ms) / should_run_every_ms));
    SIHD_LOG(debug, "Resuming scheduler");
    sched.resume();
    SIHD_LOG(debug, "Resumed scheduler");
    std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));

    SIHD_LOG(debug, "Stopping scheduler");
    sched.stop();
    SIHD_LOG(debug, "Stopped scheduler");
    EXPECT_GE(lambda_ran, ((3 * sleep_ms) / should_run_every_ms));
}

TEST_F(TestScheduler, test_sched_as_fast)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";
    Scheduler sched("sched");
    int lambda_ran = 0;
    std::function<bool()> fun = [&lambda_ran]() -> bool {
        ++lambda_ran;
        return true;
    };
    sched.add_task(new Task(fun, {.run_in = Duration(time::milli(5))}));
    sched.add_task(new Task(fun, {.run_in = Duration(time::milli(20))}));
    sched.add_task(new Task(fun, {.run_in = Duration(time::milli(30))}));
    sched.add_task(new Task(fun, {.run_in = Duration(time::milli(40))}));
    sched.add_task(new Task(fun, {.run_in = Duration(time::milli(50))}));
    sched.set_no_delay(true);
    sched.set_start_synchronised(true);

    sched.start();
    SIHD_LOG(debug, "Started scheduler");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    sched.stop();
    SIHD_LOG(debug, "Stopped scheduler");
    EXPECT_EQ(lambda_ran, 5);
}

TEST_F(TestScheduler, test_sched_burst)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";
    Scheduler sched("sched");
    sched.set_start_synchronised(true);
    std::atomic<int> lambda_ran = 0;
    std::function<bool()> fun = [&lambda_ran]() -> bool {
        ++lambda_ran;
        return true;
    };
    sched.add_task(new Task(fun, {.reschedule_time = Duration(1)}));
    std::thread t1([&]() {
        int i = 0;
        while (i < 100)
        {
            sched.start();
            std::this_thread::sleep_for(std::chrono::microseconds(200));

            sched.pause();
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            sched.resume();
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            sched.stop();
            ++i;
        }
    });
    std::thread t2([&]() {
        int i = 0;
        while (i < 100)
        {
            sched.add_task(new Task(fun, {.run_in = Duration(time::us(100))}));
            sched.add_task(new Task(fun, {.run_in = Duration(time::us(200))}));
            sched.add_task(new Task(fun, {.run_in = Duration(time::us(300))}));
            sched.add_task(new Task(fun, {.run_in = Duration(time::us(400))}));
            std::this_thread::sleep_for(std::chrono::microseconds(300));

            ++i;
        }
    });
    std::thread t3([&]() {
        int i = 0;
        while (i < 100)
        {
            Task *task = new Task(
                [] {
                    SIHD_LOG(error, "Should not be played ever");
                    return false;
                },
                {.run_in = Duration(time::seconds(303))});
            sched.add_task(task);
            std::this_thread::sleep_for(std::chrono::microseconds(500));
            ASSERT_TRUE(sched.remove_task(task));
            delete task;
            ++i;
        }
    });
    t1.join();

    t2.join();
    t3.join();
    SIHD_LOG(debug, "Total executions: {}", lambda_ran.load());
}

// clock wrapper counting every query - exposes scheduling loop health as a plain counter
class CountingSteadyClock: public IClock
{
    public:
        Timestamp now() const override
        {
            calls.fetch_add(1, std::memory_order_relaxed);
            return _clock.now();
        }
        bool is_steady() const override { return true; }
        bool start() override { return true; }
        bool stop() override { return true; }

        mutable std::atomic<int> calls = 0;

    private:
        std::chrono::steady_clock _clock;
};

// Classifies wakeups with a decade-wide chasm instead of latency tolerances: a queue change while
// sleeping must wake the worker (~160ms) and the stale far deadline cannot play before ~360ms
TEST_F(TestScheduler, test_sched_wakeups_qualifying)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Timing classification unstable under valgrind";
    Scheduler sched("sched-wakeups");

    Waitable waitable;
    std::atomic<int> seq = 0;
    std::atomic<int> bulk_ran = 0;
    int urgent_seq = -1;
    int bulk_seq = -1;
    int far_seq = -1;
    bool urgent_ran = false;
    bool far_ran = false;

    // the far deadline the worker sleeps on at start
    sched.add_task(new Task(
        [&] {
            auto lock = waitable.guard();
            far_seq = seq.fetch_add(1);
            far_ran = true;
            waitable.notify_all();
            return true;
        },
        {.run_in = Duration(time::milli(400))}));

    // a bulk of nearer one shots - only the first may wake the worker
    for (int i = 0; i < 200; ++i)
    {
        sched.add_task(new Task(
            [&] {
                ++bulk_ran;
                auto lock = waitable.guard();
                if (bulk_seq < 0)
                    bulk_seq = seq.fetch_add(1);
                return true;
            },
            {.run_in = Duration(time::milli(320))}));
    }

    sched.set_start_synchronised(true);
    sched.start();

    // let the worker fall asleep toward the far deadline
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    const auto insert_tp = steady_clock::now();

    sched.add_task(new Task(
        [&] {
            auto lock = waitable.guard();
            urgent_seq = seq.fetch_add(1);
            urgent_ran = true;
            waitable.notify_all();
            return true;
        },
        {.run_in = Duration(time::milli(160))}));

    // healthy: satisfied at ~160ms after insert - 3s ceiling for slow machines
    ASSERT_TRUE(waitable.wait_for(Duration(time::sec(3)), [&] { return urgent_ran; }));
    const auto elapsed = duration_cast<milliseconds>(steady_clock::now() - insert_tp);

    ASSERT_TRUE(waitable.wait_for(Duration(time::sec(3)), [&] { return bulk_ran == 200 && far_ran; }));

    EXPECT_LT(elapsed.count(), 260);
    // ordering sanity: urgent before bulk before far
    EXPECT_GE(urgent_seq, 0);
    EXPECT_GE(bulk_seq, 0);
    EXPECT_GE(far_seq, 0);
    EXPECT_LT(urgent_seq, bulk_seq);
    EXPECT_LT(bulk_seq, far_seq);

    sched.stop();
}

// Idle gap plus emptied queue: the worker must sleep (a handful of clock queries) and survive a
// map emptied under it - a stale-deadline spin would count millions of queries and crash.
TEST_F(TestScheduler, test_sched_idle_gap_classifying)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Timing classification unstable under valgrind";
    Scheduler sched("sched-idle");
    CountingSteadyClock clock;
    sched.set_clock(&clock);

    Waitable waitable;
    bool first_ran = false;

    sched.add_task(new Task(
        [&] {
            auto lock = waitable.guard();
            first_ran = true;
            waitable.notify_all();
            return true;
        },
        {.run_in = Duration(time::milli(20))}));

    // far behind the first: an idle gap the worker must sleep through
    Task *second = new Task([] { return true; }, {.run_in = Duration(time::milli(120))});
    sched.add_task(second);

    sched.set_start_synchronised(true);
    sched.start();

    ASSERT_TRUE(waitable.wait_for(Duration(time::sec(3)), [&] { return first_ran; }));

    // empty the queue while the worker sleeps toward the second deadline
    EXPECT_TRUE(sched.remove_task(second));
    delete second;

    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    sched.stop();

    EXPECT_LT(clock.calls.load(), 10000);
}

// A task that throws must not take the process down: the poison is swallowed, the periodic
// cadence keeps ticking and later tasks still play. Pure predicate assertions.
TEST_F(TestScheduler, test_sched_exception_survives)
{
    Scheduler sched("sched-exc");

    Waitable waitable;
    std::atomic<int> ticks = 0;
    bool after_poison_ran = false;

    sched.add_task(new Task(
        [&] {
            ++ticks;
            waitable.notify_all();
            return true;
        },
        {.reschedule_time = Duration(time::milli(15))}));
    sched.add_task(
        new Task([&]() -> bool { throw std::runtime_error("poison"); }, {.run_in = Duration(time::milli(1))}));
    sched.add_task(new Task(
        [&] {
            auto lock = waitable.guard();
            after_poison_ran = true;
            waitable.notify_all();
            return true;
        },
        {.run_in = Duration(time::milli(30))}));

    sched.set_start_synchronised(true);
    sched.start();

    EXPECT_TRUE(waitable.wait_for(Duration(time::sec(5)), [&] { return ticks.load() >= 3 && after_poison_ran; }));
    EXPECT_GE(ticks.load(), 3);

    sched.stop();
}

// Lateness policies verified by exact grid arithmetic on a frozen clock - no wall measurement.
TEST_F(TestScheduler, test_sched_grid_arithmetic_no_clock)
{
    const Timestamp frozen_now = Timestamp(time::sec(100));
    const Duration grid = Duration(time::milli(5));

    // default policy (replay_missed): the grid stays where it was put - missed runs replay in a burst
    {
        Scheduler sched("sched-grid-catchup");
        ManualClock clock(frozen_now);
        sched.set_clock(&clock);

        Waitable waitable;
        std::vector<Timestamp> played;
        Task *task = nullptr;
        task = new Task(
            [&] {
                auto lock = waitable.guard();
                if (played.size() < 8)
                    played.push_back(task->run_at);
                waitable.notify_all();
                return true;
            },
            {.run_at = frozen_now - grid * 3, .reschedule_time = grid});
        sched.add_task(task);

        sched.set_start_synchronised(true);
        sched.start();
        ASSERT_TRUE(waitable.wait_for(Duration(time::sec(3)), [&] { return played.size() >= 4; }));
        sched.stop();

        // overdue slots replayed as-is, then the future grid
        EXPECT_EQ(played[0].get(), (frozen_now - grid * 3).get());
        EXPECT_EQ(played[1].get(), (frozen_now - grid * 2).get());
        EXPECT_EQ(played[2].get(), (frozen_now - grid * 1).get());
        EXPECT_EQ(played[3].get(), frozen_now.get());
    }

    // skip_missed policy + skip_missed_on_start: jump to the next future slot, drop missed runs
    {
        Scheduler sched("sched-grid-skip");
        ManualClock clock(frozen_now);
        sched.set_clock(&clock);
        ASSERT_TRUE(sched.set_skip_missed_on_start(true));

        Waitable waitable;
        std::vector<Timestamp> played;
        Task *task = nullptr;
        task = new Task(
            [&] {
                auto lock = waitable.guard();
                if (played.size() < 8)
                    played.push_back(task->run_at);
                waitable.notify_all();
                return true;
            },
            {.run_at = frozen_now - grid * 3, .reschedule_time = grid, .late_policy = LatenessPolicy::skip_missed});
        sched.add_task(task);

        sched.set_start_synchronised(true);
        sched.start();
        // start_synchronised syncs only at thread entry: wait for the worker's first clock read
        // (_begin_run) and the post-prepare deadline check, so the skip jump below uses T under any load
        for (int i = 0; i < 10000 && clock.calls.load() < 2; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ASSERT_GE(clock.calls.load(), 2);
        clock.set(frozen_now + grid);
        ASSERT_TRUE(waitable.wait_for(Duration(time::sec(3)), [&] { return played.size() >= 1; }));
        sched.stop();

        // first slot is the next grid multiple strictly after now: (T - 3g) + 4g == T + g
        EXPECT_EQ(played[0].get(), (frozen_now + grid).get());
    }
}

TEST_F(TestScheduler, test_sched_restart_shifts_relative_tasks)
{
    const Timestamp t0 = Timestamp(time::sec(100));
    const Duration period = Duration(time::milli(10));
    const Duration stopped = Duration(time::sec(1));
    Scheduler sched("sched-restart");
    ManualClock clock(t0);
    sched.set_clock(&clock);

    Waitable waitable;
    std::vector<Timestamp> relative_runs;
    bool restarted = false;
    Task *relative = nullptr;
    relative = new Task(
        [&] {
            auto lock = waitable.guard();
            relative_runs.push_back(relative->run_at);
            waitable.notify_all();
            return true;
        },
        {.run_in = period, .reschedule_time = period});
    sched.add_task(relative);

    // due right at the restart: its run tells the restart is prepared
    sched.add_task(new Task(
        [&] {
            auto lock = waitable.guard();
            restarted = true;
            waitable.notify_all();
            return true;
        },
        {.run_at = t0 + stopped}));

    sched.set_start_synchronised(true);
    sched.start();
    sched.stop();
    clock.set(t0 + stopped);

    sched.start();
    ASSERT_TRUE(waitable.wait_for(Duration(time::sec(3)), [&] { return restarted; }));
    clock.set(t0 + stopped + period);
    ASSERT_TRUE(waitable.wait_for(Duration(time::sec(3)), [&] { return !relative_runs.empty(); }));
    sched.stop();

    EXPECT_EQ(relative_runs[0].get(), (t0 + stopped + period).get());
}

// sleep_then_spin must spend most of the wait on the cv, then poll over spin_window: a 40ms poll
// costs hundreds of thousands of clock reads vs a pure cv sleep; wide enough for coarse timers
TEST_F(TestScheduler, test_sched_spin_sleep_classification)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Timing classification unstable under valgrind";
    Scheduler sched("sched-spin");
    CountingSteadyClock clock;
    sched.set_clock(&clock);
    ASSERT_TRUE(sched.set_idle_policy(IdlePolicy::sleep_then_spin));
    ASSERT_TRUE(sched.set_spin_window(Duration(time::milli(40))));

    Waitable waitable;
    bool ran = false;

    sched.add_task(new Task(
        [&] {
            auto lock = waitable.guard();
            ran = true;
            waitable.notify_all();
            return true;
        },
        {.run_in = Duration(time::milli(120))}));

    sched.set_start_synchronised(true);
    sched.start();

    ASSERT_TRUE(waitable.wait_for(Duration(time::sec(3)), [&] { return ran; }));
    sched.stop();

    // the last 40ms of the 120ms wait were polled
    EXPECT_GT(clock.calls.load(), 1000);
}

TEST_F(TestScheduler, test_sched_remove_task_racing_play)
{
    if (test::is_run_by_valgrind())
        GTEST_SKIP() << "Timing classification unstable under valgrind";
    Scheduler sched("sched-remove-race");
    ASSERT_TRUE(sched.start());

    constexpr int task_count = 500;
    std::atomic<int> played = 0;
    int removed = 0;
    for (int i = 0; i < task_count; ++i)
    {
        Task *task = new Task(
            [&played] {
                ++played;
                return true;
            },
            {.run_in = Duration(time::us(50))});
        sched.add_task(task);
        std::this_thread::sleep_for(std::chrono::microseconds(50));
        if (sched.remove_task(task))
        {
            ++removed;
            delete task;
        }
    }
    ASSERT_TRUE(sched.stop());

    EXPECT_GE(played.load() + removed, task_count);
}

TEST_F(TestScheduler, test_sched_played_task_is_deleted_without_the_task_lock)
{
    TaskDestruction destruction;
    Scheduler scheduler("scheduler");

    scheduler.add_task(new TaskAddingOnDestroy(destruction));
    ASSERT_TRUE(scheduler.start());
    ASSERT_TRUE(destruction.waitable.wait_for(std::chrono::seconds(5), [&] { return destruction.destroying; }));

    scheduler.add_task(new Task([] { return true; }, {.run_in = std::chrono::hours(1)}));
    {
        auto guard = destruction.waitable.guard();
        destruction.task_added = true;
    }
    destruction.waitable.notify_all();
    ASSERT_TRUE(destruction.waitable.wait_for(std::chrono::seconds(5), [&] { return destruction.finished; }));

    EXPECT_TRUE(destruction.added_while_destroying);
    EXPECT_TRUE(scheduler.stop());
}

TEST_F(TestScheduler, test_sched_destroyed_right_after_start)
{
#if GTEST_HAS_DEATH_TEST
    GTEST_FLAG_SET(death_test_style, "threadsafe");

    EXPECT_EXIT(
        {
            bound_child_process();
            for (int i = 0; i < 200; ++i)
            {
                Scheduler scheduler("scheduler");
                scheduler.start();
            }
            std::_Exit(EXIT_SUCCESS);
        },
        testing::ExitedWithCode(EXIT_SUCCESS),
        "");
#else
    GTEST_SKIP() << "no death test on this platform";
#endif
}

TEST_F(TestScheduler, test_sched_stop_from_its_own_task)
{
#if GTEST_HAS_DEATH_TEST
    GTEST_FLAG_SET(death_test_style, "threadsafe");

    EXPECT_EXIT(
        {
            bound_child_process();
            Waitable waitable;
            bool stopped_from_task = false;
            {
                Scheduler scheduler("scheduler");
                scheduler.add_task(new Task([&] {
                    Defer signal([&] {
                        auto guard = waitable.guard();
                        stopped_from_task = true;
                        waitable.notify_all();
                    });
                    scheduler.stop();
                    return true;
                }));
                scheduler.start();

                waitable.wait_for(std::chrono::seconds(5), [&] { return stopped_from_task; });
                scheduler.stop();
            }
            std::_Exit(EXIT_SUCCESS);
        },
        testing::ExitedWithCode(EXIT_SUCCESS),
        "");
#else
    GTEST_SKIP() << "no death test on this platform";
#endif
}

TEST_F(TestScheduler, test_sched_restarts_after_a_stop_from_its_own_task)
{
    Waitable waitable;
    int played = 0;
    Scheduler scheduler("scheduler");
    const auto stopping_task = [&] {
        scheduler.stop();
        auto guard = waitable.guard();
        ++played;
        waitable.notify_all();
        return true;
    };

    scheduler.add_task(new Task(stopping_task));
    ASSERT_TRUE(scheduler.start());
    ASSERT_TRUE(waitable.wait_for(std::chrono::seconds(5), [&] { return played == 1; }));

    scheduler.add_task(new Task(stopping_task));
    ASSERT_TRUE(scheduler.start());
    ASSERT_TRUE(waitable.wait_for(std::chrono::seconds(5), [&] { return played == 2; }));

    EXPECT_TRUE(scheduler.stop());
}

} // namespace test
