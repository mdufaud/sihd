#include <algorithm>
#include <string>

#include <gtest/gtest.h>

#include <sihd/sys/FileWatcher.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/time.hpp>

namespace test
{
using namespace sihd::util;
using namespace sihd::sys;

class TestFileWatcherWindows: public ::testing::Test
{
    protected:
        TestFileWatcherWindows() { LoggerManager::stream(); }

        virtual ~TestFileWatcherWindows() { LoggerManager::clear_loggers(); }

        TmpDir _tmp_dir;
};

TEST_F(TestFileWatcherWindows, test_deleted_directory_is_terminated)
{
    if (os::is_run_by_wine())
        GTEST_SKIP() << "wine never completes the read of a deleted directory";
    const std::string watched = fs::combine(_tmp_dir.path(), "watched");
    ASSERT_TRUE(fs::make_directory(watched).has_value());
    FileWatcher watcher;
    watcher.set_run_timeout(Duration(time::sec(2)));
    ASSERT_TRUE(watcher.watch(watched).has_value());

    ASSERT_TRUE(fs::remove_directory(watched).has_value());
    EXPECT_TRUE(watcher.run());

    const auto terminated = std::ranges::find(watcher.events(),
                                              FileWatcherEventType::terminated,
                                              &FileWatcherEvent::type);
    ASSERT_NE(terminated, watcher.events().end());
    EXPECT_EQ(terminated->watch_path, watched);
    EXPECT_FALSE(watcher.is_watching(watched));
}

TEST_F(TestFileWatcherWindows, test_watch_file_by_bare_name)
{
    const std::string previous_cwd = fs::cwd();
    ASSERT_TRUE(fs::chdir(_tmp_dir.path()).has_value());
    Defer restore_cwd([&] { (void)fs::chdir(previous_cwd); });
    ASSERT_TRUE(fs::write("file.txt", "data").has_value());
    FileWatcher watcher;

    const auto watched = watcher.watch("file.txt");

    ASSERT_TRUE(watched.has_value()) << watched.error().message;
    EXPECT_TRUE(watcher.is_watching("file.txt"));
}

} // namespace test
