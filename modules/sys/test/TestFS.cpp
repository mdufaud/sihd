#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

#include <gtest/gtest.h>

#include <sihd/sys/File.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/env.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/sys/user.hpp>
#include <sihd/util/Array.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/str.hpp>
#include <sihd/util/time.hpp>

#if !defined(__SIHD_WINDOWS__)
# include <sys/socket.h>
# include <sys/un.h>
# include <unistd.h>
#endif

#include "test_helper.hpp"

namespace test
{
SIHD_LOGGER;
using namespace sihd::util;
using namespace sihd::sys;

class TestFS: public ::testing::Test
{
    protected:
        TestFS() { LoggerManager::stream(); }

        virtual ~TestFS() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() { fs::set_sep(this->original_slash); }

        bool log_make_dirs(std::string path)
        {
            SIHD_LOG(debug, "Making directory: {}", path);
            return std::filesystem::create_directories(path);
        }

        static std::string jailed(std::string_view root, std::string_view path)
        {
            auto res = fs::jail(root, path);
            return res ? *res : fmt::format("refused: {}", res.error().message);
        }

        char original_slash = fs::sep();
};

TEST_F(TestFS, test_fs_path)
{
    fs::set_sep('/');
    EXPECT_EQ(fs::combine("path", "test"), "path/test");
    EXPECT_EQ(fs::combine("path/to", "test"), "path/to/test");
    EXPECT_EQ(fs::combine("/path/to", "test"), "/path/to/test");
    EXPECT_EQ(fs::combine("/path/to/", "test"), "/path/to/test");
    EXPECT_EQ(fs::combine("/path/to//", "test"), "/path/to//test");
    EXPECT_EQ(fs::combine("/path/to/", "/test"), "/path/to//test");
    EXPECT_EQ(fs::combine("/path/to", "/test"), "/path/to//test");
    EXPECT_EQ(fs::combine("/", "test"), "/test");
    EXPECT_EQ(fs::combine("", "test"), "test");
    EXPECT_EQ(fs::combine("test", ""), "test/");

    EXPECT_EQ(fs::combine({"path", "to", "test"}), "path/to/test");

    EXPECT_EQ(fs::extension("/path/to/test.txt"), "txt");
    EXPECT_EQ(fs::extension("/path/to/test"), "");
    EXPECT_EQ(fs::extension(""), "");
    EXPECT_EQ(fs::extension("archive.tar.gz"), "tar.gz");
    EXPECT_EQ(fs::extension("/path/to/archive.tar.gz"), "tar.gz");

    EXPECT_EQ(fs::filename("/path/to/test.txt"), "test.txt");
    EXPECT_EQ(fs::filename("/path/to///..///test.txt"), "test.txt");
    EXPECT_EQ(fs::filename("test.txt"), "test.txt");
    EXPECT_EQ(fs::filename(""), "");

    EXPECT_EQ(fs::parent("/path/to/test.txt"), "/path/to");
    EXPECT_EQ(fs::parent("/path/to////test.txt"), "/path/to");
    EXPECT_EQ(fs::parent("/path/to"), "/path");
    EXPECT_EQ(fs::parent("/path/to/.."), "");
    EXPECT_EQ(fs::parent("/path/to/test/.."), "/path");
    EXPECT_EQ(fs::parent("/path/to/"), "/path");
    EXPECT_EQ(fs::parent("/path/to////"), "/path");

    EXPECT_EQ(fs::parent("/path"), "");
    EXPECT_EQ(fs::parent("////path"), "");
    EXPECT_EQ(fs::parent("////path//"), "");
    EXPECT_EQ(fs::parent("/"), "");
    EXPECT_EQ(fs::parent("//////"), "");
    EXPECT_EQ(fs::parent("filename.txt"), "");
    EXPECT_EQ(fs::parent("path/to/..///../..///test"), "..");
    EXPECT_EQ(fs::parent(""), "");

    EXPECT_EQ(fs::trim_path("/path/to/test", "/path/to"), "test");
    EXPECT_EQ(fs::trim_path("/path/to/test", "/path/to"), "test");
    std::string test("/path/to/test");
    EXPECT_EQ(fs::trim_path(test, "/path/"), "to/test");
    fs::trim_in_path(test, "/path");
    EXPECT_EQ(test, "to/test");

    std::vector<std::string> dirs = {
        "some/default/path/to/test",
        "some/default/path/another/test",
        "some/default/path/last",
    };
    fs::trim_in_path(dirs, "some/default/path");
    EXPECT_EQ(dirs[0], "to/test");
    EXPECT_EQ(dirs[1], "another/test");
    EXPECT_EQ(dirs[2], "last");
    EXPECT_EQ(fs::trim_path("path/to/test", "no_match/to/test"), "path/to/test");
    EXPECT_EQ(fs::trim_path("path/to/test", "to/"), "test");
    EXPECT_EQ(fs::trim_path("", "to/"), "");
    EXPECT_EQ(fs::trim_path("test", ""), "test");
    EXPECT_EQ(fs::trim_path("test", "/"), "test");
    EXPECT_EQ(fs::trim_path("test", "test"), "");

    EXPECT_EQ(fs::normalize("/path/to/the/../test"), "/path/to/test");
    EXPECT_EQ(fs::normalize("path/to/the/../test"), "path/to/test");
    EXPECT_EQ(fs::normalize("path///to//..///..///test"), "test");
    EXPECT_EQ(fs::normalize("path/to/..///../..///test"), "../test");
    EXPECT_EQ(fs::normalize("path/.."), "");
    EXPECT_EQ(fs::normalize("/path/.."), "/");
    EXPECT_EQ(fs::normalize(".."), "..");
    EXPECT_EQ(fs::normalize("path/..hidden/test"), "path/..hidden/test");
    EXPECT_EQ(fs::normalize("../../a"), "../../a");
    EXPECT_EQ(fs::normalize("a/./../b"), "b");
    EXPECT_EQ(fs::normalize("./../x"), "../x");
    EXPECT_EQ(fs::normalize(""), "");

    fs::set_sep('\\');
    if constexpr (build::is_windows)
    {
        EXPECT_EQ(fs::normalize("\\\\server\\share\\dir\\..\\file"), "\\\\server\\share\\file");
        EXPECT_EQ(fs::normalize("\\dir\\file"), "\\dir\\file");
    }
    EXPECT_EQ(fs::filename("\\path\\to\\test.txt"), "test.txt");
    EXPECT_EQ(fs::parent("\\path\\to\\test.txt"), "\\path\\to");
}

TEST_F(TestFS, test_fs_jail)
{
    fs::set_sep('/');

    EXPECT_EQ(jailed("", "any/../path"), "any/../path");

    // nonexistent root: realpath fails, jail returns the lexically-jailed candidate
    EXPECT_EQ(jailed("/srv/sihd_none", "file.txt"), "/srv/sihd_none/file.txt");
    EXPECT_EQ(jailed("/srv/sihd_none", "sub/dir/file.txt"), "/srv/sihd_none/sub/dir/file.txt");

    EXPECT_EQ(jailed("/srv/sihd_none", "/file.txt"), "/srv/sihd_none/file.txt");

    EXPECT_EQ(jailed("/srv/sihd_none/", "file.txt"), "/srv/sihd_none/file.txt");

    EXPECT_EQ(jailed("/srv/sihd_none", "sub/../file.txt"), "/srv/sihd_none/file.txt");
    EXPECT_EQ(jailed("/srv/sihd_none", "..hidden"), "/srv/sihd_none/..hidden");

    EXPECT_EQ(jailed("/srv/sihd_none", "../../etc/passwd"),
              "refused: path '../../etc/passwd' escapes '/srv/sihd_none'");
    EXPECT_EQ(jailed("/srv/sihd_none", "../ftp_evil"), "refused: path '../ftp_evil' escapes '/srv/sihd_none'");
    EXPECT_EQ(jailed("/srv/sihd_none", "/../etc/passwd"), "refused: path '/../etc/passwd' escapes '/srv/sihd_none'");

#if !defined(__SIHD_WINDOWS__)
    // symlink creation + realpath resolution are POSIX-specific (windows symlinks need privilege)
    TmpDir root_dir;
    ASSERT_TRUE(static_cast<bool>(root_dir));
    const std::string root = fs::realpath(root_dir.path());
    ASSERT_TRUE(fs::make_file_link("/etc/passwd", fs::combine(root, "escape")).has_value());
    EXPECT_EQ(jailed(root, "escape"), fmt::format("refused: path 'escape' escapes '{}'", root));

    const std::string inside = fs::combine(root, "inside.txt");
    ASSERT_TRUE(fs::write(inside, "data").has_value());
    EXPECT_EQ(jailed(root, "inside.txt"), inside);
    EXPECT_EQ(jailed(root, "not_created/file.txt"), fs::combine(root, "not_created/file.txt"));

    ASSERT_TRUE(fs::make_dir_link("/tmp", fs::combine(root, "out")).has_value());
    EXPECT_EQ(jailed(root, "out/not_created"), fmt::format("refused: path 'out/not_created' escapes '{}'", root));

    ASSERT_TRUE(fs::make_file_link("/nonexistent/target", fs::combine(root, "dangling")).has_value());
    EXPECT_EQ(jailed(root, "dangling"), "refused: path 'dangling' goes through a dangling link");
    EXPECT_EQ(jailed(root, "dangling/file.txt"), "refused: path 'dangling/file.txt' goes through a dangling link");

    EXPECT_EQ(jailed("/", "sihd_nonexistent_top/child"), "/sihd_nonexistent_top/child");
#endif
}

TEST_F(TestFS, test_fs_jail_relative_root_is_the_working_directory)
{
    const std::string working_directory = fs::cwd();

    for (const std::string_view root : {".", "./", "not_created/.."})
    {
        EXPECT_EQ(jailed(root, "not_created.txt"), fs::combine(working_directory, "not_created.txt")) << root;
        EXPECT_EQ(jailed(root, "/not_created.txt"), fs::combine(working_directory, "not_created.txt")) << root;
        EXPECT_EQ(jailed(root, "../../not_created.txt"),
                  fmt::format("refused: path '../../not_created.txt' escapes '{}'", working_directory))
            << root;
    }
}

TEST_F(TestFS, test_fs_jail_real_files)
{
    TmpDir tmp;
    ASSERT_TRUE(tmp);
    const std::string root = fs::combine(tmp.path(), "root");
    const std::string inside = fs::combine(root, "inside.txt");
    ASSERT_TRUE(fs::make_directory(root).has_value());
    ASSERT_TRUE(fs::write(inside, "inside").has_value());
    ASSERT_TRUE(fs::write(fs::combine(tmp.path(), "secret.txt"), "secret").has_value());

    EXPECT_EQ(jailed(root, "inside.txt"), fs::realpath(inside));
    EXPECT_EQ(jailed(root, "../secret.txt"), fmt::format("refused: path '../secret.txt' escapes '{}'", root));
    EXPECT_EQ(jailed(root, "../not_created.txt"), fmt::format("refused: path '../not_created.txt' escapes '{}'", root));

    if constexpr (build::is_windows)
    {
        std::string forward_root = root;
        std::ranges::replace(forward_root, '\\', '/');

        EXPECT_EQ(jailed(forward_root, "inside.txt"), fs::realpath(inside));
        EXPECT_EQ(jailed(root, "..\\secret.txt"), fmt::format("refused: path '..\\secret.txt' escapes '{}'", root));
        EXPECT_EQ(jailed(root, "..\\not_created.txt"),
                  fmt::format("refused: path '..\\not_created.txt' escapes '{}'", root));
    }
    else
    {
        const std::string link = fs::combine(tmp.path(), "link_to_root");
        ASSERT_TRUE(fs::make_file_link(root, link).has_value());

        EXPECT_EQ(jailed(link, "inside.txt"), fs::realpath(inside));
    }
}

TEST_F(TestFS, test_fs_creation)
{
    TmpDir tmp_path;
    auto tmp_path_str = tmp_path.path();

    EXPECT_TRUE(fs::exists(tmp_path_str));
    EXPECT_TRUE(fs::is_dir(tmp_path_str));
    EXPECT_FALSE(fs::is_file(tmp_path_str));
    std::string sandbox_path = fs::combine({tmp_path_str, "creation"});
    EXPECT_TRUE(this->log_make_dirs(sandbox_path));
    EXPECT_TRUE(fs::exists(sandbox_path));
    EXPECT_TRUE(fs::is_dir(sandbox_path));
    EXPECT_FALSE(fs::is_file(sandbox_path));

    std::string path_to_test = fs::combine({sandbox_path, "path", "to", "test"});
    EXPECT_TRUE(this->log_make_dirs(path_to_test));
    EXPECT_TRUE(fs::exists(path_to_test));
    EXPECT_TRUE(fs::is_dir(path_to_test));
    std::ofstream file1(fs::combine({sandbox_path, "path", "file1.txt"}));
    std::ofstream file2(fs::combine({sandbox_path, "path", "to", "file2.txt"}));
    std::ofstream file3(fs::combine({sandbox_path, "path", "to", "test", "file3.txt"}));
    EXPECT_TRUE(file1.is_open());
    EXPECT_TRUE(file2.is_open());
    EXPECT_TRUE(file3.is_open());
    // windows cannot delete a still-open file -> close before remove_directories
    file1.close();
    file2.close();
    file3.close();

    std::vector<std::string> rec_children = fs::recursive_children(sandbox_path);
    for (const auto & child : rec_children)
    {
        SIHD_LOG(debug, "recursive_children: {}", child);
    }
    EXPECT_EQ(rec_children.size(), 6u);

    std::vector<std::string> children = fs::children(fs::combine(sandbox_path, "path"));
    for (const auto & child : children)
    {
        SIHD_LOG(debug, "children: {}", child);
    }
    EXPECT_EQ(children.size(), 2u);

    std::string dirname = fs::combine(sandbox_path, "random_dir");
    EXPECT_FALSE(fs::is_dir(dirname));
    EXPECT_TRUE(log_make_dirs(dirname));
    EXPECT_TRUE(fs::is_dir(dirname));
    EXPECT_TRUE(fs::remove_directory(dirname).has_value());
    EXPECT_TRUE(fs::make_directory(dirname).has_value());
    EXPECT_TRUE(fs::remove_directory(dirname).has_value());
    EXPECT_FALSE(fs::is_dir(dirname));

#if !defined(__SIHD_WINDOWS__)
    const std::string link_target = fs::combine({sandbox_path, "path", "file1.txt"});
    const std::string link_path = fs::combine({sandbox_path, "path", "file_link"});
    EXPECT_TRUE(fs::make_file_link(link_target, link_path).has_value());
    EXPECT_TRUE(fs::is_symlink(link_path));
#endif

    EXPECT_TRUE(fs::remove_directories(sandbox_path).has_value());
    EXPECT_FALSE(fs::is_dir(path_to_test));
    EXPECT_TRUE(fs::is_dir(sandbox_path));
}

TEST_F(TestFS, test_fs_remove_directories_refuses_a_link)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "making a link needs a privilege on windows";

    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string target = fs::combine(tmp_dir.path(), "target");
    const std::string link = fs::combine(tmp_dir.path(), "link");
    ASSERT_TRUE(std::filesystem::create_directories(fs::combine(target, "kept")));
    ASSERT_TRUE(fs::make_dir_link(target, link).has_value());

    EXPECT_FALSE(fs::remove_directories(link).has_value());
    EXPECT_FALSE(fs::remove_directories(link + "/").has_value());

    EXPECT_EQ(fs::children(target), std::vector<std::string> {"kept/"});
}

TEST_F(TestFS, test_fs_write_reports_a_full_device)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "/dev/full is linux only";

    const auto written = fs::write("/dev/full", "data");

    ASSERT_FALSE(written.has_value());
    EXPECT_EQ(written.error().message, "could not close file: No space left on device");
}

TEST_F(TestFS, test_fs_copy_file_drops_the_setuid_and_setgid_bits)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "no setuid bit on windows";

    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string source = fs::combine(tmp_dir.path(), "source");
    const std::string copy = fs::combine(tmp_dir.path(), "copy");
    ASSERT_TRUE(fs::write(source, "data").has_value());
    ASSERT_TRUE(fs::permission_set(source, 06755).has_value());
    ASSERT_EQ(fs::permission_get(source), 06755U);

    ASSERT_TRUE(fs::copy_file(source, copy).has_value());

    EXPECT_EQ(fs::permission_get(copy), 0755U);
}

TEST_F(TestFS, test_fs_remove_directories_keeps_link_target)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "making a link needs a privilege on windows";

    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string target = fs::combine(tmp_dir.path(), "target");
    const std::string removed = fs::combine(tmp_dir.path(), "removed");
    ASSERT_TRUE(std::filesystem::create_directories(fs::combine(target, "kept")));
    ASSERT_TRUE(std::filesystem::create_directory(removed));
    ASSERT_TRUE(fs::make_dir_link(target, fs::combine(removed, "link")).has_value());

    EXPECT_TRUE(fs::remove_directories(removed).has_value());

    EXPECT_EQ(fs::children(removed), std::vector<std::string> {});
    EXPECT_EQ(fs::children(target), std::vector<std::string> {"kept/"});
}

TEST_F(TestFS, test_fs_remove_directories_reports_failure)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "windows has no directory write permission";
    if (user::is_root())
        GTEST_SKIP() << "root removes regardless of permissions";

    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string locked = fs::combine(tmp_dir.path(), "locked");
    const std::string locked_file = fs::combine(locked, "file");
    ASSERT_TRUE(std::filesystem::create_directory(locked));
    ASSERT_TRUE(fs::write(locked_file, "content").has_value());
    ASSERT_TRUE(fs::permission_set(locked, 0500).has_value());
    Defer restore([&] { (void)fs::permission_set(locked, 0700); });

    const auto removed = fs::remove_directories(tmp_dir.path());

    ASSERT_FALSE(removed.has_value());
    EXPECT_EQ(removed.error().code, ErrorCode::permission_denied);
    EXPECT_EQ(removed.error().message, fmt::format("could not remove file '{}': Permission denied", locked_file));
}

#if !defined(__SIHD_WINDOWS__)
TEST_F(TestFS, test_fs_children_socket_is_not_a_directory)
{
    if constexpr (build::is_emscripten)
        GTEST_SKIP() << "emscripten cannot bind a unix socket";

    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string sock_path = fs::combine(tmp_dir.path(), "sock");
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    ASSERT_GE(fd, 0);
    Defer close_fd([fd] { ::close(fd); });
    sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    ASSERT_LT(sock_path.size(), sizeof(addr.sun_path));
    std::memcpy(addr.sun_path, sock_path.c_str(), sock_path.size() + 1);
    ASSERT_EQ(::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)), 0);

    EXPECT_EQ(fs::children(tmp_dir.path()), std::vector<std::string> {"sock"});
    EXPECT_EQ(fs::recursive_children(tmp_dir.path()), std::vector<std::string> {sock_path});
    EXPECT_TRUE(fs::remove_directories(tmp_dir.path()).has_value());
    EXPECT_FALSE(fs::exists(sock_path));
}
#endif

TEST_F(TestFS, test_fs_fast_io)
{
    TmpDir tmp_path;
    std::string path = fs::combine({tmp_path.path(), "io", "test.txt"});

    std::string file_content = "hello world\n";
    EXPECT_TRUE(str::ends_with(path, fs::combine("io", "test.txt")));
    EXPECT_TRUE(this->log_make_dirs(fs::parent(path)));
    SIHD_LOG(info, "Writing file to: {}", path);
    EXPECT_TRUE(fs::write(path, file_content).has_value());
    EXPECT_EQ(fs::read_all(path).value_or(""), file_content);
    EXPECT_EQ(fs::read(path, {0, 4}).value_or(""), "hello");
    char data[10];
    EXPECT_EQ(fs::read_binary(path, data, 5), 5);
    data[5] = 0;
    EXPECT_STREQ(data, "hello");

    std::string content_z = "bin\032ary";
    EXPECT_TRUE(fs::write_binary(path, content_z).has_value());
    EXPECT_EQ(fs::read_all(path, true).value_or(""), content_z);
#if defined(__SIHD_WINDOWS__)
    // the default text mode stops at ^Z
    EXPECT_EQ(fs::read_all(path).value_or(""), "bin");
#endif

    EXPECT_FALSE(fs::read_all("/there/is/no/path.txt").has_value());
    EXPECT_FALSE(fs::write("/there/is/no/path.txt", "none").has_value());
    EXPECT_FALSE(fs::read_all("/there/is/no/path.txt").has_value());
}

TEST_F(TestFS, test_fs_write_private)
{
    TmpDir tmp_path;
    const std::string path = fs::combine({tmp_path.path(), "secret"});
    ASSERT_TRUE(fs::write(path, "a longer previous content").has_value());

    const auto saved = fs::write_private(path, "line\n");

    ASSERT_TRUE(saved.has_value()) << saved.error().message;
    EXPECT_EQ(fs::read_all(path, true).value_or(""), "line\n");
    EXPECT_EQ(fs::children(tmp_path.path()).size(), 1u);
    if constexpr (!build::is_windows)
    {
        using std::filesystem::perms;
        EXPECT_EQ(std::filesystem::status(path).permissions(), perms::owner_read | perms::owner_write);
    }
    EXPECT_FALSE(fs::write_private(fs::combine({tmp_path.path(), "missing", "secret"}), "x").has_value());
}

TEST_F(TestFS, test_fs_read_lines)
{
    TmpDir tmp_path;
    std::string path = fs::combine({tmp_path.path(), "lines.txt"});

    EXPECT_FALSE(fs::read_lines(path).has_value());

    ASSERT_TRUE(fs::write(path, "first\n\nsecond\n").has_value());
    const auto lines = fs::read_lines(path);
    ASSERT_TRUE(lines.has_value());
    ASSERT_EQ(lines->size(), 2u);
    EXPECT_EQ((*lines)[0], "first");
    EXPECT_EQ((*lines)[1], "second");
}

TEST_F(TestFS, test_fs_read_all_directory_refused)
{
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);

    const auto content = fs::read_all(tmp_dir.path());

    ASSERT_FALSE(content.has_value());
    EXPECT_EQ(content.error().code, ErrorCode::invalid_argument);
    EXPECT_EQ(content.error().message, fmt::format("could not read '{}': is a directory", tmp_dir.path()));
}

TEST_F(TestFS, test_fs_permission)
{
    TmpDir tmp_path;
    std::string path = fs::combine({tmp_path.path(), "permission"});
    std::ofstream ofs(path);
    ofs << "\n";
    ofs.close();
    EXPECT_TRUE(fs::is_readable(path));
    EXPECT_TRUE(fs::is_writable(path));

#if !defined(__SIHD_WINDOWS__)
    EXPECT_FALSE(fs::is_executable(path));

    EXPECT_TRUE(fs::permission_set(path, 0700).has_value());
    EXPECT_TRUE(fs::is_executable(path));
    EXPECT_EQ(fs::permission_get(path), 0700U);

    EXPECT_TRUE(fs::permission_rm(path, fs::permission_from_str("r--")).has_value());
    EXPECT_EQ(fs::permission_get(path), 0300U);
    EXPECT_TRUE(fs::permission_add(path, fs::permission_from_str("---r---w-")).has_value());
    EXPECT_EQ(fs::permission_get(path), 0342U);

    EXPECT_EQ(fs::permission_to_str(0750), "rwxr-x---");
    EXPECT_EQ(fs::permission_from_str("rwxr-x"), 0750U);

    EXPECT_TRUE(fs::permission_set(path, fs::permission_from_str("rwxr-x-w-")).has_value());
    EXPECT_EQ(fs::permission_get(path), 0752U);
#else
    // windows only models the read-only attribute (no rwx/owner-group-other bits)
    EXPECT_TRUE(fs::permission_set(path, fs::permission_from_str("r--r--r--")).has_value());
    EXPECT_FALSE(fs::is_writable(path));
    EXPECT_TRUE(fs::permission_set(path, fs::permission_from_str("rw-rw-rw-")).has_value());
    EXPECT_TRUE(fs::is_writable(path));
#endif
}

TEST_F(TestFS, test_fs_mount_type)
{
    if constexpr (build::is_emscripten)
        GTEST_SKIP() << "emscripten memfs has no mount table";

    // the build tree lives on a real local disk on every CI we run
    EXPECT_EQ(fs::mount_type(fs::cwd()), fs::MountType::local);

    EXPECT_EQ(fs::mount_type(""), fs::MountType::unknown);
    EXPECT_EQ(fs::mount_type("/nonexistent/zzz"), fs::MountType::unknown);

    const fs::MountType type = fs::mount_type(fs::cwd());
    if (type == fs::MountType::network || type == fs::MountType::ram || type == fs::MountType::readonly)
    {
        EXPECT_EQ(fs::storage_medium(fs::cwd()), fs::StorageMedium::unknown);
    }

#if defined(__SIHD_LINUX__) && !defined(__SIHD_ANDROID__) && !defined(__SIHD_EMSCRIPTEN__)
    // /dev/shm is tmpfs on a normal Linux host (unprivileged); guard the rare host without it
    if (fs::is_dir("/dev/shm"))
    {
        EXPECT_EQ(fs::mount_type("/dev/shm"), fs::MountType::ram);
        EXPECT_EQ(fs::storage_medium("/dev/shm"), fs::StorageMedium::unknown);
    }
#endif

#if defined(__SIHD_WINDOWS__)
    EXPECT_EQ(fs::mount_type("C:\\"), fs::MountType::local);
    EXPECT_EQ(fs::mount_type("\\\\nonexistent\\share"), fs::MountType::network);
#endif
}

TEST_F(TestFS, test_fs_storage_medium)
{
    // documents the enum, tolerates sandboxed sysfs / unresolvable backings
    const fs::StorageMedium medium = fs::storage_medium(fs::cwd());
    EXPECT_TRUE(medium == fs::StorageMedium::ssd || medium == fs::StorageMedium::hdd
                || medium == fs::StorageMedium::unknown);
}

TEST_F(TestFS, test_fs_disk_space)
{
    const auto free_bytes = fs::free_space(fs::cwd());
    const auto total_bytes = fs::total_space(fs::cwd());
    ASSERT_TRUE(free_bytes.has_value());
    ASSERT_TRUE(total_bytes.has_value());
    EXPECT_GT(*total_bytes, 0u);
    EXPECT_LE(*free_bytes, *total_bytes);
    SIHD_LOG(debug, "disk: {} / {} bytes free", *free_bytes, *total_bytes);

    EXPECT_FALSE(fs::free_space("/nonexistent/zzz").has_value());
    EXPECT_FALSE(fs::total_space("/nonexistent/zzz").has_value());
}

TEST_F(TestFS, test_fs_mounts)
{
#if defined(__SIHD_EMSCRIPTEN__)
    GTEST_SKIP() << "no /proc/mounts on emscripten";
#else
    const std::vector<fs::MountEntry> mounts = fs::mounts();
    ASSERT_FALSE(mounts.empty());
# if defined(__SIHD_WINDOWS__)
    const std::string expected_root = "C:\\";
# else
    const std::string expected_root = "/";
# endif
    bool found_root = false;
    bool found_local = false;
    for (const auto & mount : mounts)
    {
        SIHD_LOG(debug, "mount: {} on {} ({})", mount.source, mount.mount_point, mount.fs_type);
        if (mount.mount_point == expected_root)
            found_root = true;
        if (mount.type == fs::MountType::local)
            found_local = true;
    }
    EXPECT_TRUE(found_root);
    EXPECT_TRUE(found_local);
# if defined(__SIHD_LINUX__) && !defined(__SIHD_EMSCRIPTEN__)
    // pseudo filesystems have no storage backing (/dev can be devtmpfs or tmpfs; paths exist under wine's Z:)
    EXPECT_EQ(fs::mount_type("/proc"), fs::MountType::unknown);
    EXPECT_EQ(fs::mount_type("/sys"), fs::MountType::unknown);
# endif
#endif
}

TEST_F(TestFS, test_fs_times)
{
    TmpDir tmp_path;
    std::string path = fs::combine({tmp_path.path(), "times.txt"});

    EXPECT_FALSE(fs::times(path).has_value());

    ASSERT_TRUE(fs::write(path, "times").has_value());
    const auto times = fs::times(path);
    ASSERT_TRUE(times.has_value());
    EXPECT_NE(times->write.get(), 0);
    EXPECT_NE(times->access.get(), 0);
#if defined(__SIHD_WINDOWS__)
    EXPECT_NE(times->creation.get(), 0);
#endif
    if (times->creation.get() != 0)
    {
        EXPECT_LE(times->creation.get(), times->write.get());
    }

    // timestamps have a coarse granularity on some filesystems
    time::msleep(20);
    ASSERT_TRUE(fs::write(path, "times again").has_value());
    const auto times2 = fs::times(path);
    ASSERT_TRUE(times2.has_value());
    EXPECT_GT(times2->write.get(), times->write.get());
    EXPECT_EQ(fs::last_write(path).get(), times2->write.get());
}

TEST_F(TestFS, test_fs_copy_file)
{
    TmpDir tmp_path;
    const std::string src = fs::combine({tmp_path.path(), "copy_src.bin"});
    const std::string dst = fs::combine({tmp_path.path(), "copy_dst.bin"});
    const std::string dst_cancel = fs::combine({tmp_path.path(), "copy_cancel.bin"});
    const std::string same = fs::combine({tmp_path.path(), "copy_same.bin"});

    std::string content(5 * 1024 * 1024, '\0');
    for (size_t i = 0; i < content.size(); ++i)
        content[i] = (char)(i * 31 % 251);
    ASSERT_TRUE(fs::write_binary(src, content).has_value());

    // Wine lacks the CopyFile2 progress callback (kernelbase/file.c): progress and cancellation cannot be verified
    uint64_t transferred = 0;
    EXPECT_TRUE(fs::copy_file(src, dst, [&](uint64_t progress, uint64_t total) {
                    EXPECT_EQ(total, content.size());
                    EXPECT_GE(progress, transferred);
                    transferred = progress;
                    return true;
                }).has_value());

    EXPECT_TRUE(fs::are_equals(src, dst));
    if (!os::is_run_by_wine())
    {
        EXPECT_EQ(transferred, content.size());
    }
    const auto src_times = fs::times(src);
    const auto dst_times = fs::times(dst);
    ASSERT_TRUE(src_times.has_value());
    ASSERT_TRUE(dst_times.has_value());
    if constexpr (!build::is_emscripten)
    {
        EXPECT_EQ(dst_times->write.get(), src_times->write.get());
    }

    EXPECT_TRUE(fs::copy_file(src, dst).has_value());
    EXPECT_TRUE(fs::are_equals(src, dst));

    ASSERT_TRUE(fs::write_binary(dst, std::string(content.size(), 'z')).has_value());
    EXPECT_FALSE(fs::are_equals(src, dst));
    EXPECT_TRUE(fs::copy_file(src, dst).has_value());
    EXPECT_TRUE(fs::are_equals(src, dst));

    ASSERT_TRUE(fs::copy_file(src, same).has_value());
    EXPECT_FALSE(fs::copy_file(same, same).has_value());
    EXPECT_EQ(fs::file_size(same).value_or(0), content.size());

    if (!os::is_run_by_wine())
    {
        bool cancelled = false;
        EXPECT_FALSE(fs::copy_file(src, dst_cancel, [&](uint64_t progress, uint64_t total) {
                         if (progress >= total / 2)
                         {
                             cancelled = true;
                             return false;
                         }
                         return true;
                     }).has_value());
        EXPECT_TRUE(cancelled);
        EXPECT_FALSE(fs::is_file(dst_cancel));
    }

    const std::string empty_src = fs::combine({tmp_path.path(), "empty_src.bin"});
    const std::string empty_dst = fs::combine({tmp_path.path(), "empty_dst.bin"});
    ASSERT_TRUE(fs::write(empty_src, "").has_value());
    EXPECT_TRUE(fs::copy_file(empty_src, empty_dst).has_value());
    EXPECT_TRUE(fs::are_equals(empty_src, empty_dst));

    EXPECT_FALSE(fs::copy_file(fs::combine({tmp_path.path(), "nope.bin"}), dst).has_value());
}

TEST_F(TestFS, test_fs_copy_file_refused_keeps_destination)
{
    TmpDir tmp_path;
    const std::string dst = fs::combine(tmp_path.path(), "dst.txt");
    ASSERT_TRUE(fs::write(dst, "existing data").has_value());

    EXPECT_FALSE(fs::copy_file(tmp_path.path(), dst).has_value());

    EXPECT_EQ(fs::read_all(dst).value_or(""), "existing data");
}

TEST_F(TestFS, test_fs_copy_file_cancelled_keeps_destination)
{
    if (os::is_run_by_wine())
        GTEST_SKIP() << "wine lacks the CopyFile2 progress callback";

    TmpDir tmp_path;
    const std::string src = fs::combine(tmp_path.path(), "src.bin");
    const std::string dst = fs::combine(tmp_path.path(), "dst.txt");
    ASSERT_TRUE(fs::write_binary(src, std::string(5 * 1024 * 1024, 'x')).has_value());
    ASSERT_TRUE(fs::write(dst, "existing data").has_value());

    const auto copied = fs::copy_file(src, dst, [](uint64_t progress, uint64_t total) { return progress < total / 2; });

    EXPECT_FALSE(copied.has_value());
    EXPECT_EQ(fs::read_all(dst).value_or(""), "existing data");
    EXPECT_EQ(fs::children(tmp_path.path()).size(), 2u);
}

TEST_F(TestFS, test_fs_platform_paths)
{
    for (const std::string & path : {fs::config_path(), fs::data_path(), fs::cache_path(), fs::download_path()})
    {
        EXPECT_FALSE(path.empty()) << path;
        EXPECT_TRUE(fs::is_absolute(path)) << path;
    }
    EXPECT_NE(fs::config_path(), fs::cache_path());
}

#if !defined(__SIHD_WINDOWS__)

TEST_F(TestFS, test_fs_xdg_paths)
{
    const std::string override_dir = fs::combine(fs::tmp_path(), "sihd_test_xdg");

    {
        ScopedEnv cache("XDG_CACHE_HOME", override_dir);
        EXPECT_EQ(fs::cache_path(), override_dir);
    }

    // a relative value is ignored per the spec
    {
        ScopedEnv data("XDG_DATA_HOME", "relative/path");
        EXPECT_TRUE(str::ends_with(fs::data_path(), "/.local/share"));
    }

    {
        ScopedEnv no_home("HOME", std::nullopt);
        ScopedEnv no_config("XDG_CONFIG_HOME", std::nullopt);
        EXPECT_EQ(fs::config_path(), "");
    }
}

TEST_F(TestFS, test_fs_download_path)
{
    // destructor removes the directory even when an assertion aborts the test
    TmpDir tmp_config;
    ASSERT_TRUE(tmp_config);
    const std::string dirs_file = fs::combine(tmp_config.path(), "user-dirs.dirs");
    const std::string fallback = fs::combine(fs::home_path(), "Downloads");

    ScopedEnv config("XDG_CONFIG_HOME", tmp_config.path());

    EXPECT_EQ(fs::download_path(), fallback);

    ASSERT_TRUE(fs::write(dirs_file, "XDG_DOWNLOAD_DIR=\"$HOME/Telechargements\"\n").has_value());
    EXPECT_EQ(fs::download_path(), fs::combine(fs::home_path(), "Telechargements"));

    ASSERT_TRUE(fs::write(dirs_file, "XDG_DOWNLOAD_DIR=\"/data/downloads\"\n").has_value());
    EXPECT_EQ(fs::download_path(), "/data/downloads");

    ASSERT_TRUE(fs::write(dirs_file, "XDG_DOWNLOAD_DIR=\"relative/dir\"\n").has_value());
    EXPECT_EQ(fs::download_path(), fallback);

    ASSERT_TRUE(fs::write(dirs_file, "XDG_MUSIC_DIR=\"$HOME/Music\"\n").has_value());
    EXPECT_EQ(fs::download_path(), fallback);
}

#endif

TEST_F(TestFS, test_fs_hard_link_and_rename)
{
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string dir = tmp_dir.path();

    const std::string target = dir + "/target.txt";
    ASSERT_TRUE(fs::write(target, "link me").has_value());

    const std::string hard = dir + "/hard.txt";
    ASSERT_TRUE(fs::make_hard_link(target, hard).has_value());
    EXPECT_TRUE(fs::are_equals(target, hard));

    const std::string renamed = dir + "/renamed.txt";
    ASSERT_TRUE(fs::rename(hard, renamed).has_value());
    EXPECT_FALSE(fs::exists(hard));
    EXPECT_TRUE(fs::exists(renamed));
    EXPECT_TRUE(fs::are_equals(target, renamed));
}

TEST_F(TestFS, test_fs_rename_replaces_existing_file)
{
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);

    const std::string from = tmp_dir.path() + "/from.txt";
    const std::string to = tmp_dir.path() + "/to.txt";
    ASSERT_TRUE(fs::write(from, "new").has_value());
    ASSERT_TRUE(fs::write(to, "old").has_value());

    ASSERT_TRUE(fs::rename(from, to).has_value());

    EXPECT_FALSE(fs::exists(from));
    EXPECT_EQ(fs::read_all(to), "new");
}

#if !defined(__SIHD_WINDOWS__)
TEST_F(TestFS, test_fs_dir_link_and_read_link)
{
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string dir = tmp_dir.path();

    const std::string sub = dir + "/sub";
    ASSERT_TRUE(std::filesystem::create_directory(sub));

    const std::string link = dir + "/sub-link";
    ASSERT_TRUE(fs::make_dir_link(sub, link).has_value());
    const auto linked = fs::read_link(link);
    ASSERT_TRUE(linked.has_value());
    EXPECT_EQ(*linked, sub);

    const std::string file_target = dir + "/file.txt";
    ASSERT_TRUE(fs::write(file_target, "content").has_value());
    const std::string file_link = dir + "/file-link.txt";
    ASSERT_TRUE(fs::make_file_link(file_target, file_link).has_value());
    const auto file_linked = fs::read_link(file_link);
    ASSERT_TRUE(file_linked.has_value());
    EXPECT_EQ(*file_linked, file_target);
}
#endif

TEST_F(TestFS, test_fs_chdir_roundtrip)
{
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);

    const std::string previous = fs::cwd();
    Defer restore_cwd([&] { (void)fs::chdir(previous); });
    ASSERT_TRUE(fs::chdir(tmp_dir.path()).has_value());
    EXPECT_EQ(fs::cwd(), tmp_dir.path());
    EXPECT_TRUE(fs::chdir(previous).has_value());
    EXPECT_EQ(fs::cwd(), previous);

    EXPECT_FALSE(fs::chdir("/no-such-dir-sihd-chdir").has_value());
    EXPECT_EQ(fs::cwd(), previous);
}

TEST_F(TestFS, test_fs_make_tmp_directory)
{
    auto tmp1 = fs::make_tmp_directory("sihd_fs_test_");
    ASSERT_TRUE(tmp1.has_value());
    EXPECT_TRUE(fs::is_dir(*tmp1));

    auto tmp2 = fs::make_tmp_directory("sihd_fs_test_");
    ASSERT_TRUE(tmp2.has_value());
    EXPECT_NE(*tmp1, *tmp2);

    EXPECT_TRUE(fs::remove_directory(*tmp1).has_value());
    EXPECT_TRUE(fs::remove_directory(*tmp2).has_value());
    EXPECT_FALSE(fs::exists(*tmp1));
}

TEST_F(TestFS, test_fs_large_file)
{
    if constexpr (build::is_emscripten)
        GTEST_SKIP() << "memfs allocates what it truncates";

    TmpDir tmp;
    ASSERT_TRUE(tmp);

    const std::string path = fs::combine(tmp.path(), "large.bin");
    const int64_t large_size = 5LL * 1024 * 1024 * 1024;
    ASSERT_TRUE(fs::write_binary(path, "").has_value());
    ASSERT_TRUE(fs::truncate(path, large_size).has_value());

    const auto size = fs::file_size(path);
    ASSERT_TRUE(size.has_value());
    EXPECT_EQ(size.value(), static_cast<uint64_t>(large_size));
}

} // namespace test
