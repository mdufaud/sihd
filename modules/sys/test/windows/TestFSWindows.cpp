#include <windows.h>
#include <winioctl.h>

#include <array>
#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/str.hpp>

namespace test
{
using namespace sihd::util;
using namespace sihd::sys;

class TestFSWindows: public ::testing::Test
{
    protected:
        TestFSWindows() { LoggerManager::stream(); }

        virtual ~TestFSWindows() { LoggerManager::clear_loggers(); }

        // a junction needs no privilege, unlike a symbolic link
        static bool make_junction(const std::string & target, const std::string & link)
        {
            struct MountPointData
            {
                    DWORD tag;
                    WORD data_length;
                    WORD reserved;
                    WORD substitute_offset;
                    WORD substitute_length;
                    WORD print_offset;
                    WORD print_length;
                    std::array<wchar_t, 1024> path;
            };

            if (!CreateDirectoryA(link.c_str(), nullptr))
                return false;

            // NT namespace prefix of an absolute path
            const std::wstring native_target = L"\\??\\" + str::to_wstr(target);
            MountPointData data {};
            data.tag = IO_REPARSE_TAG_MOUNT_POINT;
            data.substitute_length = static_cast<WORD>(native_target.size() * sizeof(wchar_t));
            data.print_offset = static_cast<WORD>(data.substitute_length + sizeof(wchar_t));
            // 4 WORD of offsets/lengths, then both names with their NUL
            data.data_length = static_cast<WORD>(8 + data.substitute_length + 2 * sizeof(wchar_t));
            std::memcpy(data.path.data(), native_target.c_str(), data.substitute_length);

            HANDLE handle = CreateFileA(link.c_str(),
                                        GENERIC_WRITE,
                                        0,
                                        nullptr,
                                        OPEN_EXISTING,
                                        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                        nullptr);
            if (handle == INVALID_HANDLE_VALUE)
                return false;

            DWORD returned = 0;
            // 8 bytes of reparse header before the data
            const BOOL done = DeviceIoControl(handle,
                                              FSCTL_SET_REPARSE_POINT,
                                              &data,
                                              8 + data.data_length,
                                              nullptr,
                                              0,
                                              &returned,
                                              nullptr);
            CloseHandle(handle);
            return done != FALSE;
        }
};

TEST_F(TestFSWindows, test_fs_remove_directories_keeps_junction_target)
{
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string target = fs::combine(tmp_dir.path(), "target");
    const std::string removed = fs::combine(tmp_dir.path(), "removed");
    const std::string kept_file = fs::combine(target, "kept");
    ASSERT_TRUE(fs::make_directory(target).has_value());
    ASSERT_TRUE(fs::make_directory(removed).has_value());
    ASSERT_TRUE(fs::write(kept_file, "content").has_value());
    ASSERT_TRUE(make_junction(target, fs::combine(removed, "junction")));

    EXPECT_TRUE(fs::remove_directories(removed).has_value());

    // the directory itself stays: it is emptied, the junction included
    EXPECT_EQ(fs::children(removed), std::vector<std::string> {});
    EXPECT_TRUE(fs::exists(kept_file));
}

TEST_F(TestFSWindows, test_fs_remove_directories_refuses_a_junction)
{
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string target = fs::combine(tmp_dir.path(), "target");
    const std::string junction = fs::combine(tmp_dir.path(), "junction");
    const std::string kept_file = fs::combine(target, "kept");
    ASSERT_TRUE(fs::make_directory(target).has_value());
    ASSERT_TRUE(fs::write(kept_file, "content").has_value());
    ASSERT_TRUE(make_junction(target, junction));

    const auto removed = fs::remove_directories(junction);
    const auto removed_with_separator = fs::remove_directories(junction + "/");

    ASSERT_FALSE(removed.has_value());
    EXPECT_EQ(removed.error().code, ErrorCode::invalid_argument);
    EXPECT_FALSE(removed_with_separator.has_value());
    EXPECT_TRUE(fs::exists(kept_file));
}

} // namespace test
