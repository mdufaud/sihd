#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <thread>

#include <gtest/gtest.h>

#include <sihd/sys/Process.hpp>
#include <sihd/sys/ProcessInfo.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/console.hpp>
#include <sihd/sys/env.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/sys/proc.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Stopwatch.hpp>
#include <sihd/util/Synchronizer.hpp>
#include <sihd/util/Worker.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/time.hpp>

#if !defined(__SIHD_WINDOWS__)
# include <fcntl.h>
# include <sys/wait.h>
#endif

#include "test_helper.hpp"
#if !defined(__SIHD_WINDOWS__)
# include "linux/userns_child.hpp"
#endif

namespace test
{
SIHD_LOGGER;
using namespace sihd::util;
using namespace sihd::sys;

namespace
{

std::vector<std::string> cmd_list()
{
#if defined(__SIHD_WINDOWS__)
    return {"cmd", "/c", "dir"};
#else
    return {"ls", "-la"};
#endif
}

std::vector<std::string> cmd_echo_hello_world()
{
#if defined(__SIHD_WINDOWS__)
    return {"cmd", "/c", "echo", "hello", "world"};
#else
    return {"echo", "hello", "world"};
#endif
}

// stdin -> stdout passthrough (windows sort only flushes at stdin EOF)
std::vector<std::string> cmd_stdin_passthrough()
{
#if defined(__SIHD_WINDOWS__)
    return {"sort"};
#else
    return {"cat"};
#endif
}

std::vector<std::string> cmd_bad_path()
{
#if defined(__SIHD_WINDOWS__)
    return {"cmd", "/c", "type", "Z:\\bli\\blah\\blouh"};
#else
    return {"ls", "/bli/blah/blouh"};
#endif
}

std::vector<std::string> cmd_sleep()
{
    return {helper_path(), "sleep", "10"};
}

#if defined(__SIHD_WINDOWS__)
constexpr const char *expected_hello_world = "hello world\r\n";
#else
constexpr const char *expected_hello_world = "hello world\n";
#endif

} // namespace

class TestProcess: public ::testing::Test
{
    protected:
        TestProcess() { LoggerManager::stream(); }

        virtual ~TestProcess() { LoggerManager::clear_loggers(); }

        virtual void SetUp()
        {
            if constexpr (!Process::supported)
            {
                GTEST_SKIP() << "subprocess (fork/exec) not supported on this platform";
            }
        }

        virtual void TearDown() {}

        TmpDir _tmp_dir;
};

TEST_F(TestProcess, test_process_service)
{
    if (console::is_interactive() == false)
        GTEST_SKIP() << "Is an interactive test";
    if (os::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";

    std::vector<std::string> res;
    std::string output;
    Process proc(cmd_stdin_passthrough());
    Waitable waitable;

    proc.stdin_from("hello")
        .stdout_to([&res, &waitable](std::string_view buffer) {
            auto guard = waitable.guard();
            res.emplace_back(buffer);
            SIHD_LOG(debug, "{}", buffer);
        })
        .stderr_close();

    Worker worker([&proc]() { return proc.start(); });

    ASSERT_TRUE(worker.start_sync_worker("proc"));

    std::this_thread::sleep_for(std::chrono::milliseconds(20));

#if !defined(__SIHD_WINDOWS__)
    ASSERT_FALSE(res.empty());
    EXPECT_EQ(res.back(), "hello");

    auto cat_write_plus_polling_time = std::chrono::milliseconds(15);

    proc.stdin_from("world");
    waitable.wait_for(cat_write_plus_polling_time);
    EXPECT_EQ(res.back(), "world");

    proc.stdin_from("how");
    waitable.wait_for(cat_write_plus_polling_time);
    EXPECT_EQ(res.back(), "how");

    proc.stdin_from("are");
    waitable.wait_for(cat_write_plus_polling_time);
    EXPECT_EQ(res.back(), "are");

    proc.stdin_from("you");
    waitable.wait_for(cat_write_plus_polling_time);

    EXPECT_TRUE(proc.stop());
    EXPECT_TRUE(worker.stop_worker());

    EXPECT_EQ(res.back(), "you");
#else
    proc.stdin_from("world");
    proc.stdin_from("how");
    proc.stdin_from("are");
    proc.stdin_from("you");
    proc.stdin_close();

    waitable.wait_for(std::chrono::milliseconds(500), [&res] { return !res.empty(); });

    EXPECT_TRUE(proc.stop());
    EXPECT_TRUE(worker.stop_worker());

    ASSERT_FALSE(res.empty());
    EXPECT_EQ(res.back(), "helloworldhowareyou");
#endif
}

TEST_F(TestProcess, test_process_service_runs_to_exit)
{
    Process proc({helper_path(), "sleep", "0"});

    const bool first = proc.start();
    const bool exited = proc.has_exited();
    const bool second = proc.start();

    EXPECT_TRUE(first);
    EXPECT_TRUE(exited);
    EXPECT_TRUE(second);
    EXPECT_TRUE(proc.has_exited());
    EXPECT_EQ((int)proc.return_code(), 0);
}

TEST_F(TestProcess, test_process_execute_again_forgets_the_previous_child)
{
    Process proc({helper_path(), "sleep", "0"});
    ASSERT_TRUE(proc.execute());
    ASSERT_TRUE(proc.wait_exit().value_or(false));
    ASSERT_TRUE(proc.has_exited());
    proc.clear_argv();
    proc.add_argv({helper_path(), "sleep", "5"});

    ASSERT_TRUE(proc.execute());

    EXPECT_FALSE(proc.has_exited());
    EXPECT_FALSE(proc.has_terminated());
    proc.terminate();
}

TEST_F(TestProcess, test_process_service_stop_kills_child)
{
    Process proc({helper_path(), "sleep", "60"});
    bool started = false;

    std::jthread runner([&proc, &started] { started = proc.start(); });
    EXPECT_TRUE(proc.wait_ready(Duration(time::sec(5))));
    Stopwatch watch;
    EXPECT_TRUE(proc.stop());
    runner.join();
    const Duration stop_time = watch.time();

    EXPECT_TRUE(started);
    EXPECT_FALSE(proc.is_process_running());
    EXPECT_LT(stop_time, Duration(time::sec(1)));
}

TEST_F(TestProcess, test_process_simple)
{
    Process proc(cmd_list());

    const auto not_started = proc.wait_any();
    ASSERT_TRUE(not_started.has_value());
    EXPECT_FALSE(not_started.value());
    EXPECT_TRUE(proc.execute());
    EXPECT_TRUE(proc.wait_any().value_or(false));
    EXPECT_TRUE(proc.has_exited());
    EXPECT_EQ((int)proc.return_code(), 0);
}

TEST_F(TestProcess, test_process_argument_boundaries)
{
    std::string output;
    proc::Options options;
    options.stdout_callback = [&](std::string_view text) {
        output += text;
    };
    const std::vector<std::string> args = {helper_path(), "args", "a b", "", "a\"b", "tail\\", "a b\\"};
    auto result = proc::execute(args, options);
    EXPECT_EQ(result.get(), 0);
    if constexpr (build::is_windows)
        EXPECT_EQ(output, "a b\r\n\r\na\"b\r\ntail\\\r\na b\\\r\n");
    else
        EXPECT_EQ(output, "a b\n\na\"b\ntail\\\na b\\\n");
}

TEST_F(TestProcess, test_process_out)
{
    std::string output;
    Process proc(cmd_echo_hello_world());

    proc.stdout_to([&output](std::string_view buffer) { output = buffer; });
    EXPECT_EQ(output, "");
    EXPECT_TRUE(proc.execute());
    EXPECT_EQ(output, "");
    EXPECT_TRUE(proc.wait_any().value_or(false));
    EXPECT_TRUE(proc.terminate());
    EXPECT_EQ(output, expected_hello_world);

    output.clear();
    proc.clear();
    proc.stdout_to(output);
    EXPECT_TRUE(proc.execute());
    EXPECT_TRUE(proc.wait_any().value_or(false));
    EXPECT_TRUE(proc.terminate());
    EXPECT_EQ(output, expected_hello_world);

    EXPECT_TRUE(proc.has_exited());
    EXPECT_EQ((int)proc.return_code(), 0);
}

TEST_F(TestProcess, test_process_in_cat)
{
    if (console::is_interactive() == false)
        GTEST_SKIP() << "Is an interactive test";
    Process proc(cmd_stdin_passthrough());
    std::string output;

    proc.stdin_from("hello world");
    proc.stdout_to(output);
    EXPECT_TRUE(proc.execute());

    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    proc.stdin_from("1");
    proc.stdin_from("2");

    constexpr int ms_timeout = 20;

#if !defined(__SIHD_WINDOWS__)
    proc.read_pipes(ms_timeout);
    proc.read_pipes(ms_timeout);

    EXPECT_EQ(output, "hello world12");

    proc.stdin_from("3");
    proc.read_pipes(ms_timeout);
    EXPECT_EQ(output, "hello world123");

    EXPECT_TRUE(proc.terminate());
#else
    proc.stdin_from("3");
    proc.stdin_close();
    (void)proc.wait_any();
    proc.read_pipes(ms_timeout);
    EXPECT_TRUE(proc.terminate());
    EXPECT_EQ(output, "hello world123");
#endif
    EXPECT_TRUE(proc.has_exited());
    EXPECT_EQ((int)proc.return_code(), 0);
}

TEST_F(TestProcess, test_process_in_wc)
{
    if (console::is_interactive() == false)
        GTEST_SKIP() << "Is an interactive test";
    if (os::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";

#if !defined(__SIHD_WINDOWS__)
    Process proc {"wc", "-c"};
    constexpr const char *expected_result = "11\n";
#else
    // no byte-count command on windows: passthrough proves closing stdin flushes the child and ends it
    Process proc(cmd_stdin_passthrough());
    constexpr const char *expected_result = "hello world";
#endif
    std::string result;

    proc.stdin_from("hello world");
    proc.stdout_to([&result](std::string_view buffer) { result = buffer; });

    EXPECT_TRUE(proc.execute());

    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    proc.stdin_close();

    (void)proc.wait_any();

    EXPECT_TRUE(proc.terminate());
    EXPECT_EQ(result, expected_result);
    EXPECT_TRUE(proc.has_exited());
    EXPECT_EQ((int)proc.return_code(), 0);
}

TEST_F(TestProcess, test_process_file_in)
{
    if (os::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";

    std::string test_file = fs::combine(_tmp_dir.path(), "file_in_hello.txt");

    SIHD_LOG(info, "Writing file for 'cat' input: {}", test_file);
    EXPECT_TRUE(fs::write(test_file, "hello world").has_value());

    if (console::is_interactive() == false)
        GTEST_SKIP() << "Is an interactive test";

    Process proc(cmd_stdin_passthrough());
    std::string output;
    EXPECT_TRUE(proc.stdin_from_file(test_file));
    proc.stdout_to(output);
    EXPECT_TRUE(proc.execute());
    EXPECT_TRUE(proc.wait_any().value_or(false));
    EXPECT_TRUE(proc.terminate());
    EXPECT_EQ(output, "hello world");
    EXPECT_TRUE(proc.has_exited());
    EXPECT_EQ((int)proc.return_code(), 0);
}

TEST_F(TestProcess, test_process_file_out)
{
    std::string test_file = fs::combine(_tmp_dir.path(), "file_out_output.txt");

    Process proc(cmd_echo_hello_world());

    EXPECT_TRUE(proc.stdout_to_file(test_file));
    EXPECT_EQ(fs::read_all(test_file).value(), "");
    EXPECT_TRUE(proc.execute());
    EXPECT_TRUE(proc.wait_any().value_or(false));
    EXPECT_TRUE(proc.terminate());
    // fs::read_all opens in text mode by default, so CRLF is normalized to LF
    EXPECT_EQ(fs::read_all(test_file).value(), "hello world\n");
    EXPECT_TRUE(proc.has_exited());
    EXPECT_EQ((int)proc.return_code(), 0);
}

TEST_F(TestProcess, test_process_file_out_replaces_content)
{
    const std::string path = fs::combine(_tmp_dir.path(), "file_out_replaced.txt");
    ASSERT_TRUE(fs::write(path, "previous content, longer than the new one\n").has_value());
    Process proc(cmd_echo_hello_world());
    ASSERT_TRUE(proc.stdout_to_file(path));

    ASSERT_TRUE(proc.execute());
    ASSERT_TRUE(proc.wait_any().value_or(false));
    EXPECT_TRUE(proc.terminate());

    EXPECT_EQ(fs::read_all(path).value_or(""), "hello world\n");
}

#if !defined(__SIHD_WINDOWS__)
TEST_F(TestProcess, test_process_stdout_and_stderr_to_same_fd)
{
    for (const bool force_fork : {false, true})
    {
        const std::string path = fs::combine(_tmp_dir.path(), fmt::format("same_fd_{}.txt", force_fork));
        const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        ASSERT_GE(fd, 0);
        Process proc({"sh", "-c", "echo out; echo err >&2"});
        proc.set_force_fork(force_fork);
        proc.stdout_to(fd);
        proc.stderr_to(fd);

        ASSERT_TRUE(proc.execute());
        ASSERT_TRUE(proc.wait_exit().value_or(false));
        EXPECT_TRUE(proc.terminate());

        EXPECT_EQ(fs::read_all(path).value_or(""), "out\nerr\n") << "force_fork=" << force_fork;
    }
}
#endif

#if !defined(__SIHD_WINDOWS__)
// windows CreateProcess cannot run an in-process function child (no fork): function-based Process is unix-only
TEST_F(TestProcess, test_process_file_out_err)
{
    std::string stdout_path = fs::combine(_tmp_dir.path(), "file_out_err_stdout.txt");
    std::string stderr_path = fs::combine(_tmp_dir.path(), "file_out_err_stderr.txt");

    Process proc([]() -> int {
        std::cout << "hello world";
        std::cerr << "nope";
        return 1;
    });

    std::string out;
    std::string err;
    EXPECT_TRUE(proc.stdout_to_file(stdout_path));
    EXPECT_TRUE(proc.stderr_to_file(stderr_path));

    SIHD_TRACE("Redirecting stdout to: {}", stdout_path);
    SIHD_TRACE("Redirecting stderr to: {}", stderr_path);

    EXPECT_TRUE(proc.execute());
    EXPECT_TRUE(proc.wait_any().value_or(false));
    EXPECT_TRUE(proc.terminate());

    EXPECT_TRUE(proc.has_exited());
    EXPECT_EQ((int)proc.return_code(), 1);

    EXPECT_EQ(fs::read_all(stdout_path).value(), "hello world");
    EXPECT_EQ(fs::read_all(stderr_path).value(), "nope");
}
#endif

TEST_F(TestProcess, test_process_close)
{
    Process proc(cmd_list());
    proc.stdout_close().stderr_close();
    EXPECT_TRUE(proc.execute().has_value());
    (void)proc.wait_exit();
    EXPECT_TRUE(proc.terminate());
    EXPECT_TRUE(proc.has_exited());
#if !defined(__SIHD_WINDOWS__)
    EXPECT_EQ((int)proc.return_code(), 2);
#endif

    if (console::is_interactive() == false)
        GTEST_SKIP() << "Is an interactive test";
    Process cat(cmd_stdin_passthrough());
    cat.stdin_close().stderr_close();
    EXPECT_TRUE(cat.execute());

    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    EXPECT_TRUE(cat.terminate());
    EXPECT_TRUE(cat.has_exited());
#if !defined(__SIHD_WINDOWS__)
    EXPECT_EQ((int)cat.return_code(), 1);
#else
    EXPECT_EQ((int)cat.return_code(), 0);
#endif
}

TEST_F(TestProcess, test_process_chain)
{
    if (console::is_interactive() == false)
        GTEST_SKIP() << "Is an interactive test";
    std::string output;
#if !defined(__SIHD_WINDOWS__)
    Process echo {"echo", "hello world"};
    Process wc {"wc", "-c"};
    Process cat {"cat", "-e"};
    constexpr const char *expected_chain = "12$\n";
#else
    // no wc/cat on windows: chain two sort passthroughs behind echo
    Process echo {"cmd", "/c", "echo", "hello", "world"};
    Process wc {"sort"};
    Process cat {"sort"};
    constexpr const char *expected_chain = "hello world\r\n";
#endif

    echo.stdout_to(wc);
    wc.stdout_to(cat);
    cat.stdout_to(output);

    EXPECT_TRUE(echo.execute());
    EXPECT_TRUE(wc.execute());
    EXPECT_TRUE(cat.execute());

    EXPECT_TRUE(echo.wait_any().value_or(false));
    EXPECT_TRUE(echo.terminate());

    std::this_thread::sleep_for(std::chrono::milliseconds(5));

    EXPECT_TRUE(wc.wait_any().value_or(false));
    EXPECT_TRUE(wc.terminate());
    EXPECT_TRUE(cat.terminate());

    EXPECT_EQ(output, expected_chain);

    EXPECT_TRUE(echo.has_exited());
    EXPECT_EQ((int)echo.return_code(), 0);

    EXPECT_TRUE(wc.has_exited());
    EXPECT_EQ((int)wc.return_code(), 0);

    EXPECT_TRUE(cat.has_exited());
    EXPECT_EQ((int)cat.return_code(), 0);
}

TEST_F(TestProcess, test_process_stderr)
{
    std::string output;
    Process proc(cmd_bad_path());

    proc.stderr_to(output);
    EXPECT_TRUE(proc.execute().has_value());
    (void)proc.wait_exit();
    EXPECT_TRUE(proc.terminate());
    EXPECT_TRUE(proc.terminate());
    EXPECT_TRUE(proc.terminate());
    EXPECT_TRUE(proc.has_exited());
#if !defined(__SIHD_WINDOWS__)
    EXPECT_EQ(output, "ls: cannot access '/bli/blah/blouh': No such file or directory\n");
    EXPECT_EQ((int)proc.return_code(), 2);
#else
    // windows error text differs -> assert the invariant: stderr produced, non-zero return
    EXPECT_FALSE(output.empty());
    EXPECT_NE((int)proc.return_code(), 0);
#endif
}

#if !defined(__SIHD_WINDOWS__)
// windows TerminateProcess exits with a code, never "by signal": signal-exit semantics are unix-only
TEST_F(TestProcess, test_process_signal_kill)
{
    if (console::is_interactive() == false)
        GTEST_SKIP() << "Is an interactive test";
    Process cat {"cat"};

    EXPECT_TRUE(cat.execute().has_value());
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_TRUE(cat.kill(SIGTERM).has_value());
    (void)cat.wait_exit();
    EXPECT_FALSE(cat.has_exited());
    EXPECT_TRUE(cat.has_exited_by_signal());
    SIHD_TRACE("Signal exit number: {}", cat.signal_exit_number());
    EXPECT_EQ(cat.signal_exit_number(), SIGTERM);
}

TEST_F(TestProcess, test_process_signal_stop)
{
    if (console::is_interactive() == false)
        GTEST_SKIP() << "Is an interactive test";
    Process cat {"cat"};

    EXPECT_TRUE(cat.execute().has_value());
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_TRUE(cat.kill(SIGSTOP).has_value());
    (void)cat.wait_stop();
    EXPECT_TRUE(cat.has_stopped_by_signal());
    SIHD_TRACE("Signal stop number: {}", cat.signal_stop_number());
    EXPECT_EQ(cat.signal_stop_number(), SIGSTOP);

    EXPECT_TRUE(cat.kill(SIGCONT).has_value());
    (void)cat.wait_continue();

    EXPECT_TRUE(cat.kill(SIGTERM).has_value());
    (void)cat.wait_exit();
    EXPECT_TRUE(cat.has_exited_by_signal());
    EXPECT_EQ(cat.signal_exit_number(), SIGTERM);
}

TEST_F(TestProcess, test_process_fun)
{
    Process proc([]() -> int {
        std::cout << "hello world";

        char *env = getenv("TOTO");
        if (env != nullptr)
            std::cout << " " << env;

        env = getenv("TO_REMOVE");
        if (env != nullptr)
            std::cerr << "= FAILED TO REMOVE ENV VAR = ";

        std::cerr << "nope";
        return 1;
    });

    proc.env_set("TOTO", "tata");
    EXPECT_EQ(proc.env_get("TOTO").value_or(""), "tata");
    proc.env_load({"TOTO=titi"});
    EXPECT_EQ(proc.env_get("TOTO").value_or(""), "titi");

    proc.env_set("TO_REMOVE", "-");
    proc.env_rm("TO_REMOVE");

    std::string out;
    std::string err;
    proc.stdout_to(out);
    proc.stderr_to(err);

    EXPECT_TRUE(proc.execute());
    EXPECT_TRUE(proc.wait_any().value_or(false));
    EXPECT_TRUE(proc.terminate());

    EXPECT_TRUE(proc.has_exited());
    EXPECT_EQ((int)proc.return_code(), 1);

    EXPECT_EQ(out, "hello world titi");
    EXPECT_EQ(err, "nope");
}

TEST_F(TestProcess, test_process_fun_env_rm_and_clear)
{
    ASSERT_TRUE(env::set("SIHD_TEST_PARENT_VAR", "parent").has_value());
    Defer unset([] { (void)env::unset("SIHD_TEST_PARENT_VAR"); });
    const auto child = []() -> int {
        return getenv("SIHD_TEST_PARENT_VAR") == nullptr ? 0 : 1;
    };
    Process removed(child);
    removed.env_rm("SIHD_TEST_PARENT_VAR");
    Process cleared(child);
    cleared.env_clear();

    ASSERT_TRUE(removed.execute());
    ASSERT_TRUE(removed.wait_exit().value_or(false));
    ASSERT_TRUE(cleared.execute());
    ASSERT_TRUE(cleared.wait_exit().value_or(false));

    EXPECT_EQ(removed.return_code(), 0);
    EXPECT_EQ(cleared.return_code(), 0);
}

TEST_F(TestProcess, test_process_fun_throw_stays_in_child)
{
    Process proc([]() -> int { throw std::runtime_error("child failure"); });

    EXPECT_TRUE(proc.execute());
    EXPECT_TRUE(proc.wait_exit().value_or(false));

    EXPECT_TRUE(proc.has_exited());
    EXPECT_EQ(proc.return_code(), Process::failure_return_code);
}

TEST_F(TestProcess, test_process_core_dump_terminates)
{
    Process proc {"sh", "-c", "ulimit -c unlimited 2>/dev/null; kill -ABRT $$"};

    EXPECT_TRUE(proc.execute());
    (void)proc.wait_exit();
    if (proc.has_core_dumped() == false)
        GTEST_SKIP() << "core dumps disabled";

    EXPECT_TRUE(proc.has_terminated());
    EXPECT_FALSE(proc.is_process_running());
    EXPECT_FALSE(proc.kill(SIGKILL).has_value());
    EXPECT_TRUE(proc.terminate());
}

TEST_F(TestProcess, test_process_wait_no_hang_on_running_child)
{
    Process proc(cmd_sleep());
    ASSERT_TRUE(proc.execute());

    const auto waited = proc.wait_no_hang();

    ASSERT_TRUE(waited.has_value());
    EXPECT_FALSE(*waited);
    EXPECT_TRUE(proc.terminate());
}

TEST_F(TestProcess, test_process_reaped_elsewhere_terminates)
{
    Process proc {"true"};

    EXPECT_TRUE(proc.execute());
    siginfo_t info {};
    EXPECT_EQ(waitid(P_PID, static_cast<id_t>(proc.pid()), &info, WEXITED), 0);

    EXPECT_TRUE(proc.wait_no_hang().value_or(false));
    EXPECT_TRUE(proc.has_terminated());
    EXPECT_FALSE(proc.is_process_running());
    EXPECT_EQ(proc.pid(), -1);
    EXPECT_FALSE(proc.kill(SIGKILL).has_value());
    EXPECT_TRUE(proc.terminate());
}

TEST_F(TestProcess, test_process_terminate_stopped_child)
{
    Process proc {cmd_sleep()};

    EXPECT_TRUE(proc.execute());
    EXPECT_TRUE(proc.kill(SIGSTOP).has_value());
    siginfo_t info {};
    EXPECT_EQ(waitid(P_PID, static_cast<id_t>(proc.pid()), &info, WSTOPPED | WNOWAIT), 0);

    EXPECT_TRUE(proc.terminate());
    EXPECT_TRUE(proc.has_exited_by_signal());
    EXPECT_EQ(proc.signal_exit_number(), SIGKILL);
}
#endif

TEST_F(TestProcess, test_process_terminate_does_not_wait_behind_a_blocking_wait)
{
    Process proc {cmd_sleep()};
    ASSERT_TRUE(proc.execute());

    std::jthread waiter([&proc] { (void)proc.wait_exit(); });
    // the waiter has no event to signal once it sits in the blocking wait: give it the time to get there
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    Stopwatch watch;
    const bool terminated = proc.terminate();
    const Duration terminate_time = watch.time();
    waiter.join();

    EXPECT_TRUE(terminated);
    EXPECT_LT(terminate_time, Duration(time::sec(1)));
}

TEST_F(TestProcess, test_process_bad_cmd)
{
    if (os::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy under valgrind";
    Process proc {"ellesse", "-la"};
    if (os::is_run_by_qemu())
    {
        // qemu breaks posix_spawn exec-failure report: spawn "succeeds", child execve fails and _exit(127)
        EXPECT_TRUE(proc.execute());
        EXPECT_TRUE(proc.wait_any().value_or(false));
        EXPECT_EQ((int)proc.return_code(), 127);
    }
    else
    {
        EXPECT_FALSE(proc.execute().has_value());
        const auto not_started = proc.wait_any();
        ASSERT_TRUE(not_started.has_value());
        EXPECT_FALSE(not_started.value());
        EXPECT_EQ((int)proc.return_code(), 255);
    }

#if !defined(__SIHD_WINDOWS__)

    EXPECT_TRUE(proc.reset());
    proc.set_force_fork(true);

    // the forked child reports its failed exec
    EXPECT_FALSE(proc.execute().has_value());
    EXPECT_FALSE(proc.wait_any().value_or(true));
    EXPECT_EQ((int)proc.return_code(), 255);
#endif
}

TEST_F(TestProcess, test_process_failed_execution_forgets_the_previous_code)
{
    if (os::is_run_by_qemu())
        GTEST_SKIP() << "qemu breaks posix_spawn exec-failure report";
    Process proc {helper_path(), "sleep", "0"};
    ASSERT_TRUE(proc.execute().has_value());
    ASSERT_TRUE(proc.wait_any().value_or(false));
    ASSERT_EQ((int)proc.return_code(), 0);

    proc.set_chdir("/does/not/exist");

    EXPECT_FALSE(proc.execute().has_value());
    EXPECT_EQ((int)proc.return_code(), 255);
}

TEST_F(TestProcess, test_process_exec_simple)
{
    auto exit_code = proc::execute(cmd_echo_hello_world());
    ASSERT_EQ(exit_code.wait_for(std::chrono::milliseconds(1000)), std::future_status::ready);
    ASSERT_EQ(exit_code.get(), 0);
}

TEST_F(TestProcess, test_process_exec_stdout)
{
    std::string printed;
    proc::Options options({.stdout_callback = [&printed](std::string_view stdout_str) { printed += stdout_str; }});
    auto exit_code = proc::execute(cmd_echo_hello_world(), options);
    ASSERT_EQ(exit_code.wait_for(std::chrono::milliseconds(1000)), std::future_status::ready);
    ASSERT_EQ(exit_code.get(), 0);
    EXPECT_EQ(printed, expected_hello_world);
}

TEST_F(TestProcess, test_process_exec_stderr)
{
    std::string printed;
    proc::Options options({.stderr_callback = [&printed](std::string_view stderr_str) { printed += stderr_str; }});
    auto exit_code = proc::execute(cmd_bad_path(), options);
    ASSERT_EQ(exit_code.wait_for(std::chrono::milliseconds(1000)), std::future_status::ready);
#if !defined(__SIHD_WINDOWS__)
    ASSERT_EQ(exit_code.get(), 2);
    EXPECT_EQ(printed, "ls: cannot access '/bli/blah/blouh': No such file or directory\n");
#else
    EXPECT_NE(exit_code.get(), 0);
    EXPECT_FALSE(printed.empty());
#endif
}

TEST_F(TestProcess, test_process_exec_stdin)
{
    std::string stdin_input = "hello world";
    std::string printed;
    proc::Options options({.timeout = std::chrono::milliseconds(100),
                           .to_stdin = stdin_input,
                           .stdout_callback = [&printed](std::string_view stdout_str) { printed += stdout_str; }});
    auto exit_code = proc::execute(cmd_stdin_passthrough(), options);
    ASSERT_EQ(exit_code.wait_for(std::chrono::milliseconds(200)), std::future_status::ready);
    ASSERT_EQ(exit_code.get(), 0);
    EXPECT_EQ(printed, "hello world");
}

TEST_F(TestProcess, test_process_stdin_larger_than_pipe)
{
    const std::string input(1024 * 1024, 'x');
    std::string output;
    Process proc({helper_path(), "count-stdin"});
    proc.stdin_from(input).stdin_close_after_exec(true).stdout_to(output);

    EXPECT_TRUE(proc.start());

    EXPECT_EQ(output, build::is_windows ? "1048576\r\n" : "1048576\n");
    EXPECT_EQ((int)proc.return_code(), 0);
}

TEST_F(TestProcess, test_process_stdin_write_never_blocks)
{
    const std::string input(1024 * 1024, 'x');
    Process proc({helper_path(), "sleep", "5"});
    proc.stdin_from(std::string());
    ASSERT_TRUE(proc.execute());

    Stopwatch watch;
    proc.stdin_from(input);
    const Duration write_time = watch.time();

    EXPECT_TRUE(proc.terminate());
    EXPECT_LT(write_time, Duration(time::sec(1)));
}

TEST_F(TestProcess, test_process_stdin_closed_drops_input)
{
    Process proc({helper_path(), "sleep", "5"});
    proc.stdin_from(std::string());
    ASSERT_TRUE(proc.execute());
    proc.stdin_close();

    proc.stdin_from(std::string(1024 * 1024, 'x'));

    EXPECT_FALSE(proc.can_read_pipes());
    EXPECT_TRUE(proc.terminate());
}

TEST_F(TestProcess, test_process_stdin_not_replaced_while_running)
{
    const std::string input_path = fs::combine(_tmp_dir.path(), "input.txt");
    ASSERT_TRUE(fs::write(input_path, "replaced").has_value());
    std::string output;
    Process proc({helper_path(), "count-stdin"});
    proc.stdin_from("hello").stdout_to(output);
    ASSERT_TRUE(proc.execute());

    EXPECT_THROW(proc.stdin_from_file(input_path), std::logic_error);
    EXPECT_THROW(proc.stdin_from(Process::FileDescType {}), std::logic_error);
    proc.stdin_from(" world").stdin_close();
    ASSERT_TRUE(proc.wait_exit().value_or(false));
    EXPECT_TRUE(proc.terminate());

    EXPECT_EQ(output, build::is_windows ? "11\r\n" : "11\n");
    EXPECT_TRUE(proc.stdin_from_file(input_path));
}

TEST_F(TestProcess, test_process_pipes_end_at_eof)
{
    std::string output;
    Process proc({helper_path(), "print-bytes", "10"});
    proc.stdout_to(output);
    ASSERT_TRUE(proc.execute());
    EXPECT_TRUE(proc.can_read_pipes());

    while (proc.read_pipes(1000))
        ;

    EXPECT_EQ(output.size(), 10u);
    EXPECT_FALSE(proc.can_read_pipes());
    EXPECT_TRUE(proc.terminate());
}

TEST_F(TestProcess, test_process_terminate_drains_output)
{
    std::string output;
    // two read chunks, within the 4 KiB default windows pipe the finished child must fit in
    Process proc({helper_path(), "print-bytes", "4096"});
    proc.stdout_to(output);
    ASSERT_TRUE(proc.execute());
    ASSERT_TRUE(proc.wait_exit().value_or(false));

    EXPECT_TRUE(proc.terminate());

    EXPECT_EQ(output.size(), 4096u);
}

TEST_F(TestProcess, test_process_exec_timeout)
{
    if (os::is_run_by_valgrind())
        GTEST_SKIP() << "Buggy with valgrind";
    proc::Options options({.timeout = std::chrono::milliseconds(80)});
    auto exit_code = proc::execute(cmd_sleep(), options);
    ASSERT_EQ(exit_code.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
    // wide margin: under wine/qemu the kill + reap after the 80ms timeout lands late
    ASSERT_EQ(exit_code.wait_for(std::chrono::milliseconds(1000)), std::future_status::ready);
    ASSERT_EQ(exit_code.get(), 255);
}

TEST_F(TestProcess, test_process_exec_not_found)
{
    auto exit_code = proc::execute({"not-a-binary-that-exists"});
    ASSERT_EQ(exit_code.wait_for(std::chrono::milliseconds(200)), std::future_status::ready);
    if (os::is_run_by_valgrind() || os::is_run_by_qemu())
    {
        // Value 127 is returned by /bin/sh when the given command is not found within your PATH
        ASSERT_EQ(exit_code.get(), 127);
    }
    else
    {
        ASSERT_EQ(exit_code.get(), 255);
    }
}

TEST_F(TestProcess, test_process_child_policy)
{
    auto mask = sched::affinity(os::pid());
    ASSERT_TRUE(mask.has_value());

    auto own_nice = sched::nice(static_cast<pid_t>(os::pid()));
    ASSERT_TRUE(own_nice.has_value());
    const int child_nice = std::max(*own_nice, 10);

    Process proc(cmd_sleep());

    ASSERT_TRUE(proc.set_nice(child_nice));
    ASSERT_TRUE(proc.set_affinity(*mask));
    ASSERT_TRUE(proc.execute());

    auto nice = sched::nice(static_cast<pid_t>(proc.pid()));
    ASSERT_TRUE(nice.has_value());
    EXPECT_EQ(*nice, child_nice);

    auto child_mask = sched::affinity(static_cast<pid_t>(proc.pid()));
    ASSERT_TRUE(child_mask.has_value());
    EXPECT_EQ(*child_mask, *mask);

    ASSERT_TRUE(proc.terminate());
}

TEST_F(TestProcess, test_process_child_scheduler)
{
    if constexpr (build::is_windows || build::is_emscripten)
        GTEST_SKIP() << "scheduler policies are a linux feature";
    auto probe = sched::scheduler(os::pid());
    if (probe.has_value() == false)
        GTEST_SKIP() << "sched syscalls unavailable: " << probe.error().message;

    Process proc(cmd_sleep());

    ASSERT_TRUE(proc.set_scheduler(sched::Policy::batch, sched::Priority {}));
    ASSERT_TRUE(proc.execute());

    auto child_policy = sched::scheduler(static_cast<pid_t>(proc.pid()));
    ASSERT_TRUE(child_policy.has_value()) << child_policy.error().message;
    EXPECT_EQ(*child_policy, sched::Policy::batch);

    ASSERT_TRUE(proc.terminate());
}

TEST_F(TestProcess, test_process_exec_policy_options)
{
    auto mask = sched::affinity(os::pid());
    ASSERT_TRUE(mask.has_value());

    proc::Options options({
        .nice = 5,
        .scheduler_policy = sched::Policy::batch,
        .scheduler_priority = {},
        .affinity = *mask,
    });

    auto exit_code = proc::execute(cmd_echo_hello_world(), options);
    ASSERT_EQ(exit_code.wait_for(std::chrono::milliseconds(500)), std::future_status::ready);
    ASSERT_EQ(exit_code.get(), 0);
}

TEST_F(TestProcess, test_process_pipes_stay_out_of_other_children)
{
    std::string output;
    Process reader({helper_path(), "count-stdin"});
    reader.stdin_from("data").stdout_to(output);
    ASSERT_TRUE(reader.execute());
    Process sibling(cmd_sleep());
    ASSERT_TRUE(sibling.execute());

    Stopwatch watch;
    reader.stdin_close();

    // a sibling holding the stdin write end delays the reader's end of file until the sibling dies
    EXPECT_TRUE(reader.wait_exit().value_or(false));
    EXPECT_LT(watch.time(), Duration(time::sec(5)));
    EXPECT_EQ((int)reader.return_code(), 0);
    EXPECT_TRUE(sibling.terminate());
}

#if !defined(__SIHD_WINDOWS__)

TEST_F(TestProcess, test_process_chroot_without_force_fork)
{
    Process proc({helper_path(), "print-bytes", "0"});
    proc.set_chroot("/sihd_no_such_jail");

    ASSERT_TRUE(proc.execute());

    ASSERT_TRUE(proc.wait_exit().value_or(false));
    EXPECT_EQ((int)proc.return_code(), 2);
}

TEST_F(TestProcess, test_process_chroot_starts_at_the_jail_root)
{
    expect_in_userns({}, [] {
        TmpDir jail;
        // the test cwd lies outside the jail: a kept cwd climbs back to the real root
        Process proc([] { return fs::exists("../../../../../../../../../../etc/passwd") ? 1 : 0; });
        proc.set_chroot(jail.path());
        if (!proc.execute() || !proc.wait_exit().value_or(false))
            return 2;
        return static_cast<int>(proc.return_code());
    });
}

TEST_F(TestProcess, test_process_keeps_the_caller_descriptors_open)
{
    const std::string input_path = fs::combine(_tmp_dir.path(), "caller_in.txt");
    const std::string output_path = fs::combine(_tmp_dir.path(), "caller_out.txt");
    ASSERT_TRUE(fs::write(input_path, "data").has_value());
    const int input_fd = ::open(input_path.c_str(), O_RDONLY | O_CLOEXEC);
    ASSERT_GE(input_fd, 0);
    const int output_fd = ::open(output_path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    ASSERT_GE(output_fd, 0);
    Process proc({"cat"});
    proc.stdin_from(input_fd);
    proc.stdout_to(output_fd);

    ASSERT_TRUE(proc.execute());
    ASSERT_TRUE(proc.wait_exit().value_or(false));
    const bool input_open = fcntl(input_fd, F_GETFD) != -1;
    const bool output_open = fcntl(output_fd, F_GETFD) != -1;
    ::close(input_fd);
    ::close(output_fd);

    EXPECT_TRUE(input_open);
    EXPECT_TRUE(output_open);
}

TEST_F(TestProcess, test_process_stdout_to_stderr_keeps_the_child_stderr)
{
    for (const bool force_fork : {false, true})
    {
        const std::string path = fs::combine(_tmp_dir.path(), fmt::format("to_stderr_{}.txt", force_fork));
        Process outer([&path, force_fork]() -> int {
            const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
            if (fd < 0 || dup2(fd, STDERR_FILENO) < 0)
                return 1;
            Process inner({"sh", "-c", "echo out; echo err >&2"});
            inner.set_force_fork(force_fork);
            inner.stdout_to(STDERR_FILENO);
            if (!inner.execute() || !inner.wait_exit().value_or(false))
                return 2;
            return 0;
        });
        outer.set_force_fork(true);
        ASSERT_TRUE(outer.execute());
        ASSERT_TRUE(outer.wait_exit().value_or(false));

        EXPECT_EQ((int)outer.return_code(), 0);
        EXPECT_EQ(fs::read_all(path).value_or(""), "out\nerr\n") << "force_fork=" << force_fork;
    }
}

TEST_F(TestProcess, test_process_function_child_holds_no_pipe_of_another_process)
{
    std::array<int, 2> release {-1, -1};
    ASSERT_TRUE(make_fd_pair(release));
    std::string output;
    Process reader({"cat"});
    reader.stdin_from("");
    reader.stdout_to(output);
    ASSERT_TRUE(reader.execute());
    Process holder([&release]() -> int {
        char byte = 0;
        return read_fd(release[0], &byte, 1) == 1 ? 0 : 1;
    });
    ASSERT_TRUE(holder.execute());

    reader.stdin_close();
    const bool reached_end = reader.read_pipes(2000);

    EXPECT_EQ(write_fd(release[1], "x", 1), 1);
    EXPECT_TRUE(holder.wait_exit().value_or(false));
    EXPECT_EQ((int)holder.return_code(), 0);
    reader.terminate();
    close_fd(release[0]);
    close_fd(release[1]);
    EXPECT_TRUE(reached_end);
}

TEST_F(TestProcess, test_process_function_child_keeps_the_caller_pipes)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "no fork";
    std::array<int, 2> request {-1, -1};
    std::array<int, 2> answer {-1, -1};
    ASSERT_TRUE(make_fd_pair(request));
    ASSERT_TRUE(make_fd_pair(answer));
    Process child([&request, &answer]() -> int {
        char byte = 0;
        if (read_fd(request[0], &byte, 1) != 1)
            return 1;
        return write_fd(answer[1], &byte, 1) == 1 ? 0 : 2;
    });

    ASSERT_EQ(write_fd(request[1], "x", 1), 1);
    ASSERT_TRUE(child.execute());
    ASSERT_TRUE(child.wait_exit().value_or(false));
    ASSERT_EQ((int)child.return_code(), 0);
    char answered = 0;
    const auto received = read_fd(answer[0], &answered, 1);
    for (const int fd : {request[0], request[1], answer[0], answer[1]})
        close_fd(fd);

    EXPECT_EQ(received, 1);
    EXPECT_EQ(answered, 'x');
}

TEST_F(TestProcess, test_process_kill_while_another_thread_reaps)
{
    Process proc({helper_path(), "sleep", "0"});
    ASSERT_TRUE(proc.execute());
    Synchronizer start_line(2);

    std::jthread prober([&proc, &start_line] {
        (void)start_line.sync(std::chrono::seconds(5));
        while (proc.kill(0).has_value())
            ;
    });
    (void)start_line.sync(std::chrono::seconds(5));
    const bool exited = proc.wait_exit().value_or(false);
    prober.join();

    EXPECT_TRUE(exited);
    EXPECT_EQ(proc.pid(), -1);
}

TEST_F(TestProcess, test_process_forked_exec_failure_is_reported)
{
    if (os::is_run_by_valgrind() || os::is_run_by_qemu())
        GTEST_SKIP() << "exec failure is not reported by posix_spawn";
    Process spawned {"sihd_no_such_binary"};
    Process forked {"sihd_no_such_binary"};
    forked.set_force_fork(true);

    const auto spawn_result = spawned.execute();
    const auto fork_result = forked.execute();
    if (fork_result.has_value())
        (void)forked.wait_exit();

    ASSERT_FALSE(spawn_result.has_value());
    ASSERT_FALSE(fork_result.has_value());
    EXPECT_EQ(fork_result.error().code, spawn_result.error().code);
}

TEST_F(TestProcess, test_process_failed_execute_closes_its_pipes)
{
    if (os::is_run_by_valgrind() || os::is_run_by_qemu())
        GTEST_SKIP() << "exec failure is not reported by posix_spawn";
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "the open fds are counted in /proc";
    std::string out;
    std::string err;
    const auto fds_before = ProcessInfo(os::pid()).metrics().fd_count;

    {
        Process proc {"sihd_no_such_binary"};
        proc.stdout_to(out).stderr_to(err).stdin_from("x");
        EXPECT_FALSE(proc.execute().has_value());
    }

    EXPECT_EQ(ProcessInfo(os::pid()).metrics().fd_count, fds_before);
}

TEST_F(TestProcess, test_process_replaced_output_closes_its_pipe)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "the open fds are counted in /proc";
    TmpDir tmp_dir;
    const auto fds_before = ProcessInfo(os::pid()).metrics().fd_count;

    {
        Process proc;
        proc.stdout_to([](std::string_view) {});
        proc.stdout_to(STDERR_FILENO);
        proc.stdout_close();
        proc.stderr_to([](std::string_view) {});
        ASSERT_TRUE(proc.stderr_to_file(fs::combine(tmp_dir.path(), "err")));
        proc.stderr_close();
        EXPECT_EQ(ProcessInfo(os::pid()).metrics().fd_count, fds_before);
    }

    EXPECT_NE(fcntl(STDERR_FILENO, F_GETFD), -1);
}
#endif

} // namespace test
