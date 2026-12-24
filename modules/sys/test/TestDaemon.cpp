#include <csignal>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <wait_for.hpp>

#include <gtest/gtest.h>

#include <sihd/sys/Daemon.hpp>
#include <sihd/sys/FileMutex.hpp>
#include <sihd/sys/Process.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/sys/user.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/str.hpp>

#include "test_helper.hpp"

#if defined(__SIHD_LINUX__) && !defined(__SIHD_EMSCRIPTEN__)
# include <sys/prctl.h>
# include <sys/resource.h>
# include <sys/wait.h>
# include <unistd.h>

# include <sihd/sys/linux/prctl.hpp>
#endif

namespace test
{
SIHD_LOGGER;
using namespace sihd::util;
using namespace sihd::sys;

class TestDaemon: public ::testing::Test
{
    protected:
        TestDaemon() { LoggerManager::stream(); }

        virtual ~TestDaemon() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}

#if defined(__SIHD_LINUX__) && !defined(__SIHD_EMSCRIPTEN__)
        // run_daemon_to_end adopts the daemon: without it the body never runs
        static bool emulator_refuses_subreaper()
        {
            return os::is_run_by_qemu()
                   && (!linux_::prctl::set_child_subreaper(true) || !linux_::prctl::set_child_subreaper(false));
        }

        static std::optional<int> run_daemon_to_end(const std::string & pid_file, const std::function<int()> & body)
        {
            TmpDir report_dir;
            const std::string report = fs::combine(report_dir.path(), "status");
            const std::string pid_report = fs::combine(report_dir.path(), "pid");

            Process adopter([&]() -> int {
                if (prctl(PR_SET_CHILD_SUBREAPER, 1) != 0)
                    return 1;
                const rlimit no_core {0, 0};
                setrlimit(RLIMIT_CORE, &no_core);
                alarm(20);
                const pid_t starter = fork();
                if (starter < 0)
                    return 1;
                if (starter == 0)
                {
                    alarm(10);
                    const int code = body();
                    _exit(code);
                }
                std::string statuses;
                int status = 0;
                for (pid_t pid = wait(&status); pid > 0; pid = wait(&status))
                    statuses += fmt::format("{} {}\n", pid, status);
                return fs::write(report, statuses).has_value() ? 0 : 1;
            });
            adopter.set_force_fork(true);
            if (!adopter.execute() || !adopter.wait_exit().value_or(false) || adopter.return_code() != 0)
                return std::nullopt;

            std::ifstream pid_stream(pid_file);
            int daemon_pid = -1;
            pid_stream >> daemon_pid;
            std::ifstream status_stream(report);
            int pid = 0;
            int status = 0;
            while (status_stream >> pid >> status)
            {
                if (pid == daemon_pid)
                    return status;
            }
            return std::nullopt;
        }
#endif
};

TEST_F(TestDaemon, test_daemon_unknown_user_group_refused)
{
    Daemon daemon("daemon");
    EXPECT_FALSE(daemon.set_user("no-such-user-sihd"));
    EXPECT_FALSE(daemon.set_group("no-such-group-sihd"));
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string pid_file = tmp_dir.path() + "/daemon.pid";
    ASSERT_TRUE(daemon.set_pid_file_path(pid_file));
    ASSERT_TRUE(daemon.set_working_dir_path(tmp_dir.path()));
    EXPECT_EQ(daemon.pid_file(), pid_file);
    EXPECT_EQ(daemon.working_dir(), tmp_dir.path());
}

TEST_F(TestDaemon, test_daemon_umask_is_octal_text)
{
    if constexpr (!Daemon::supported)
        GTEST_SKIP() << "no daemon on this platform";

    Daemon daemon("daemon");
    EXPECT_EQ(daemon.umask(), 0077u);

    EXPECT_TRUE(daemon.set_conf_str("umask", "0027").has_value());
    EXPECT_EQ(daemon.umask(), 0027u);

    EXPECT_FALSE(daemon.set_umask("0999"));
    EXPECT_FALSE(daemon.set_umask("01000"));
    EXPECT_FALSE(daemon.set_umask(01000));
    EXPECT_FALSE(daemon.set_umask(""));
    EXPECT_EQ(daemon.umask(), 0027u);
}

#if defined(__SIHD_LINUX__)
TEST_F(TestDaemon, test_daemon_resolves_user_group)
{
    if constexpr (build::is_statically_linked)
        GTEST_SKIP() << "the daemon user/group conf resolves through NSS, unavailable in static binaries";
    Daemon daemon("daemon");
    ASSERT_TRUE(daemon.set_user("root"));
    EXPECT_TRUE(daemon.user_id().valid());
    EXPECT_EQ(daemon.user_id().native(), 0u);
    ASSERT_TRUE(daemon.set_group("root"));
    EXPECT_TRUE(daemon.group_id().valid());
}
#endif

#if defined(__SIHD_LINUX__)
TEST_F(TestDaemon, test_daemon_pid_file_lifecycle)
{
    if constexpr (build::is_emscripten)
        GTEST_SKIP() << "emscripten has no process spawn";

    if (os::is_run_by_valgrind())
        GTEST_SKIP() << "fork under valgrind";
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string pid_file = tmp_dir.path() + "/daemon.pid";
    const std::string work_dir = tmp_dir.path() + "/work";
    ASSERT_TRUE(std::filesystem::create_directory(work_dir));

    Process daemon_proc({helper_path(), "daemonize", pid_file, work_dir, "1"});
    ASSERT_TRUE(daemon_proc.execute().has_value());
    ASSERT_TRUE(daemon_proc.wait_any().value_or(false));

    int daemon_pid = -1;
    ASSERT_TRUE(wait_for([&] {
        std::ifstream stream(pid_file);
        return static_cast<bool>(stream >> daemon_pid) && daemon_pid > 0;
    }));
    EXPECT_EQ(::kill(daemon_pid, 0), 0);

    EXPECT_TRUE(wait_for([&] { return fs::exists(pid_file) == false; }, std::chrono::seconds(5)));
}

TEST_F(TestDaemon, test_daemon_replaces_stale_pid_file)
{
    if constexpr (build::is_emscripten)
        GTEST_SKIP() << "emscripten has no process spawn";

    if (os::is_run_by_valgrind())
        GTEST_SKIP() << "fork under valgrind";
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string pid_file = tmp_dir.path() + "/daemon.pid";
    const std::string work_dir = tmp_dir.path() + "/work";
    ASSERT_TRUE(std::filesystem::create_directory(work_dir));
    ASSERT_TRUE(fs::write(pid_file, "99999\n").has_value());

    Process daemon_proc({helper_path(), "daemonize", pid_file, work_dir, "1"});
    ASSERT_TRUE(daemon_proc.execute().has_value());
    ASSERT_TRUE(daemon_proc.wait_any().value_or(false));
    std::string content;
    const bool replaced = wait_for([&] {
        content = fs::read_all(pid_file).value_or("");
        return !content.empty() && content != "99999\n" && content.back() == '\n';
    });

    ASSERT_TRUE(replaced);
    // the daemon pid is not known here: one line, not the stale one
    const std::string pid_line(str::trim(content));
    EXPECT_EQ(str::split(content, '\n'), std::vector<std::string> {pid_line});
    EXPECT_NE(pid_line, "99999");
    EXPECT_TRUE(wait_for([&] { return fs::exists(pid_file) == false; }, std::chrono::seconds(5)));
}
#endif

#if defined(__SIHD_LINUX__) && !defined(__SIHD_EMSCRIPTEN__)
TEST_F(TestDaemon, test_daemon_refused_by_the_lock_keeps_the_pid_file)
{
    if (os::is_run_by_valgrind())
        GTEST_SKIP() << "fork under valgrind";
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string pid_file = tmp_dir.path() + "/daemon.pid";
    ASSERT_TRUE(fs::write(pid_file, "4242\n").has_value());
    FileMutex running_daemon(pid_file);
    ASSERT_TRUE(running_daemon.try_lock());

    Process second([&pid_file]() -> int {
        Daemon daemon("second");
        daemon.set_pid_file_path(pid_file);
        return daemon.run() ? 1 : 0;
    });
    second.set_force_fork(true);
    ASSERT_TRUE(second.execute());
    ASSERT_TRUE(second.wait_exit().value_or(false));

    EXPECT_EQ((int)second.return_code(), 0);
    EXPECT_EQ(fs::read_all(pid_file).value_or("<removed>"), "4242\n");
}

TEST_F(TestDaemon, test_daemon_crash_is_not_a_clean_exit)
{
    if (os::is_run_by_valgrind() || os::is_run_by_qemu())
        GTEST_SKIP() << "fork and signal status under an emulator";
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP() << "tsan never delivers a signal raised in a forked child";
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string pid_file = tmp_dir.path() + "/daemon.pid";

    const std::optional<int> status = run_daemon_to_end(pid_file, [&]() -> int {
        Daemon daemon("crashing");
        daemon.set_pid_file_path(pid_file);
        daemon.set_working_dir_path(tmp_dir.path());
        if (!daemon.run())
            return 1;
        raise(SIGSEGV);
        return 0;
    });

    ASSERT_TRUE(status.has_value());
    const bool clean_exit = WIFEXITED(*status) && WEXITSTATUS(*status) == 0;
    EXPECT_FALSE(clean_exit);
}

TEST_F(TestDaemon, test_daemon_group_alone_is_applied_or_refused)
{
    if (os::is_run_by_valgrind())
        GTEST_SKIP() << "fork under valgrind";
    if (emulator_refuses_subreaper())
        GTEST_SKIP() << "this qemu has no PR_SET_CHILD_SUBREAPER";
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string pid_file = tmp_dir.path() + "/daemon.pid";
    const std::string group_report = tmp_dir.path() + "/group";
    const gid_t other_group = getegid() + 1;

    (void)run_daemon_to_end(pid_file, [&]() -> int {
        Daemon daemon("grouped");
        daemon.set_pid_file_path(pid_file);
        daemon.set_working_dir_path(tmp_dir.path());
        daemon.set_group(user::GroupId::from_native(other_group));
        if (!daemon.run())
            return 1;
        return fs::write(group_report, std::to_string(getegid())).has_value() ? 0 : 1;
    });

    const std::string expected = geteuid() == 0 ? std::to_string(other_group) : "no daemon";
    EXPECT_EQ(fs::read_all(group_report).value_or("no daemon"), expected);
}

TEST_F(TestDaemon, test_daemon_group_alone_already_held_starts)
{
    if (os::is_run_by_valgrind())
        GTEST_SKIP() << "fork under valgrind";
    if (emulator_refuses_subreaper())
        GTEST_SKIP() << "this qemu has no PR_SET_CHILD_SUBREAPER";
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string pid_file = tmp_dir.path() + "/daemon.pid";
    const std::string group_report = tmp_dir.path() + "/group";
    const gid_t own_group = getegid();

    (void)run_daemon_to_end(pid_file, [&]() -> int {
        Daemon daemon("grouped");
        daemon.set_pid_file_path(pid_file);
        daemon.set_working_dir_path(tmp_dir.path());
        daemon.set_group(user::GroupId::from_native(own_group));
        if (!daemon.run())
            return 1;
        return fs::write(group_report, std::to_string(getegid())).has_value() ? 0 : 1;
    });

    EXPECT_EQ(fs::read_all(group_report).value_or("no daemon"), std::to_string(own_group));
}

TEST_F(TestDaemon, test_daemon_does_not_write_its_pid_through_a_link)
{
    if (os::is_run_by_valgrind())
        GTEST_SKIP() << "fork under valgrind";
    if (emulator_refuses_subreaper())
        GTEST_SKIP() << "this qemu has no PR_SET_CHILD_SUBREAPER";
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string pid_file = tmp_dir.path() + "/daemon.pid";
    const std::string victim = tmp_dir.path() + "/victim";
    ASSERT_TRUE(fs::write(victim, "victim content").has_value());
    std::filesystem::create_symlink(victim, pid_file);

    (void)run_daemon_to_end(pid_file, [&]() -> int {
        Daemon daemon("linked");
        daemon.set_pid_file_path(pid_file);
        daemon.set_working_dir_path(tmp_dir.path());
        return daemon.run() ? 0 : 1;
    });

    EXPECT_EQ(fs::read_all(victim).value_or("<removed>"), "victim content");
}
#endif

} // namespace test
