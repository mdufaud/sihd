#include <winsock2.h>

#include <windows.h>

#include <array>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <sihd/sys/Process.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>

#include "../test_helper.hpp"

using enum sihd::util::ErrorCode;

namespace test
{
using namespace sihd::util;
using namespace sihd::sys;

class TestProcessWindows: public ::testing::Test
{
    protected:
        TestProcessWindows() { LoggerManager::stream(); }

        virtual ~TestProcessWindows() { LoggerManager::clear_loggers(); }

        std::string tmp_file(std::string_view name) const { return fs::combine(_tmp_dir.path(), name); }

        TmpDir _tmp_dir;
};

TEST_F(TestProcessWindows, test_batch_file_is_refused)
{
    const std::string batch = this->tmp_file("tool.bat");
    const std::string marker = this->tmp_file("injected");
    ASSERT_TRUE(fs::write(batch, "@echo off\n").has_value());
    Process proc(std::vector<std::string> {batch, "x&echo.>injected"});
    proc.set_chdir(_tmp_dir.path());

    const auto executed = proc.execute();
    if (executed)
        (void)proc.wait_exit(5000);

    ASSERT_FALSE(executed.has_value());
    EXPECT_EQ(executed.error().code, invalid_argument);
    EXPECT_FALSE(fs::exists(marker));
}

TEST_F(TestProcessWindows, test_batch_name_variants_are_refused)
{
    ASSERT_TRUE(fs::write(this->tmp_file("tool.cmd"), "@echo off\n").has_value());
    const std::string previous_cwd = fs::cwd();
    ASSERT_TRUE(fs::chdir(_tmp_dir.path()).has_value());
    Defer restore_cwd([&] { (void)fs::chdir(previous_cwd); });
    // windows drops trailing dots and spaces, and ignores the case
    Process proc({".\\tool.CMD. ."});

    const auto executed = proc.execute();

    ASSERT_FALSE(executed.has_value());
    EXPECT_EQ(executed.error().code, invalid_argument);
}

TEST_F(TestProcessWindows, test_bare_name_is_found_in_system_directory)
{
    Process proc({"cmd", "/c", "exit 3"});

    ASSERT_TRUE(proc.execute().has_value());
    ASSERT_TRUE(proc.wait_exit(5000).value_or(false));

    EXPECT_EQ(proc.return_code(), 3);
}

TEST_F(TestProcessWindows, test_stdout_to_file_append_keeps_content)
{
    const std::string output = this->tmp_file("output");
    ASSERT_TRUE(fs::write(output, "previous content;").has_value());
    Process proc({helper_path(), "args", "appended"});

    ASSERT_TRUE(proc.stdout_to_file(output, true));
    ASSERT_TRUE(proc.execute().has_value());
    ASSERT_TRUE(proc.wait_exit(5000).value_or(false));

    EXPECT_EQ(fs::read_all(output, true).value_or(""), "previous content;appended\r\n");
}

TEST_F(TestProcessWindows, test_output_to_unopenable_file_fails)
{
    const std::string output = fs::combine(this->tmp_file("missing_directory"), "output");
    Process proc({helper_path(), "args"});

    EXPECT_FALSE(proc.stdout_to_file(output));
    EXPECT_FALSE(proc.stderr_to_file(output));
}

TEST_F(TestProcessWindows, test_bare_name_ignores_current_directory)
{
    std::array<char, MAX_PATH + 1> system_dir {};
    ASSERT_NE(GetSystemDirectoryA(system_dir.data(), static_cast<UINT>(system_dir.size())), 0u);
    ASSERT_TRUE(
        fs::copy_file(fs::combine(system_dir.data(), "cmd.exe"), this->tmp_file("sihd_cwd_probe.exe")).has_value());
    const std::string previous_cwd = fs::cwd();
    ASSERT_TRUE(fs::chdir(_tmp_dir.path()).has_value());
    Defer restore_cwd([&] { (void)fs::chdir(previous_cwd); });
    Process proc({"sihd_cwd_probe", "/c", "exit"});

    const auto executed = proc.execute();
    if (executed)
        (void)proc.wait_exit(5000);

    EXPECT_FALSE(executed.has_value());
}

TEST_F(TestProcessWindows, test_child_does_not_inherit_handles_of_another_process)
{
    const std::string output = this->tmp_file("output");
    Process configured({helper_path(), "args"});
    ASSERT_TRUE(configured.stdout_to_file(output));
    Process other({helper_path(), "sleep", "30"});
    ASSERT_TRUE(other.execute().has_value());
    Defer kill_other([&other] {
        (void)other.kill();
        (void)other.wait_exit(5000);
    });

    configured.stdout_close();

    // a handle still held by the other child refuses the deletion with ERROR_SHARING_VIOLATION
    EXPECT_TRUE(fs::remove_file(output).has_value());
}

TEST_F(TestProcessWindows, test_stdout_to_handle_not_inheritable)
{
    const std::string output = this->tmp_file("output");
    HANDLE handle = CreateFileA(output.c_str(),
                                GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr,
                                CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL,
                                nullptr);
    ASSERT_NE(handle, INVALID_HANDLE_VALUE);
    Process proc({helper_path(), "args", "written"});

    // the process owns the handle from here
    proc.stdout_to(handle);
    ASSERT_TRUE(proc.execute().has_value());
    ASSERT_TRUE(proc.wait_exit(5000).value_or(false));

    EXPECT_EQ(fs::read_all(output, true).value_or(""), "written\r\n");
}

} // namespace test
