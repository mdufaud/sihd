#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <sihd/sys/Process.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/ansi.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/str.hpp>
#include <sihd/zip/ZipFile.hpp>
#include <sihd/zip/zip.hpp>

using enum sihd::util::ErrorCode;

namespace test
{
SIHD_LOGGER;
using namespace sihd::zip;
using namespace sihd::util;
using namespace sihd::sys;
class TestZip: public ::testing::Test
{
    protected:
        TestZip() { LoggerManager::stream(); }

        virtual ~TestZip() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}

        static bool make_archive(const std::string & archive_path, const std::string & entry_name)
        {
            ZipFile archive(archive_path);
            return archive.add_file(entry_name, "content").has_value() && archive.close().has_value();
        }

        // the entries keep their content, their headers announce 0 bytes
        static void declare_empty_entries(const std::string & archive_path)
        {
            // offset of the uncompressed size behind the signature of a local, then of a central header
            const std::vector<std::pair<std::string, size_t>> headers {{"PK\x03\x04", 22}, {"PK\x01\x02", 24}};
            std::string archive = fs::read_all(archive_path, true).value_or("");
            for (const auto & [signature, size_offset] : headers)
            {
                size_t found = 0;
                for (size_t pos = archive.find(signature); pos != std::string::npos;
                     pos = archive.find(signature, pos + 1))
                {
                    archive.replace(pos + size_offset, sizeof(uint32_t), sizeof(uint32_t), '\0');
                    ++found;
                }
                ASSERT_EQ(found, 2u);
            }
            ASSERT_TRUE(fs::write_binary(archive_path, {archive.data(), archive.size()}).has_value());
        }
};

TEST_F(TestZip, test_zip_tools)
{
    sihd::sys::TmpDir tmp_dir;

    const auto origin_path = fs::combine(tmp_dir.path(), "origin");
    const auto test_path = fs::combine(origin_path, "test");
    ASSERT_TRUE(fs::make_directories(test_path).has_value());
    ASSERT_TRUE(fs::make_directory(fs::combine(test_path, "one")).has_value());
    ASSERT_TRUE(fs::make_directory(fs::combine(test_path, "two")).has_value());
    ASSERT_TRUE(fs::write(fs::combine({test_path, "one", "file.txt"}), str::generate_random(10100)).has_value());

    const auto archive_path = fs::combine(tmp_dir.path(), "archive.zip");
    ASSERT_TRUE(sihd::zip::zip(test_path, archive_path).has_value());
    EXPECT_TRUE(fs::exists(archive_path));

    const auto unzipped_path = fs::combine(tmp_dir.path(), "unzipped");
    ASSERT_TRUE(sihd::zip::unzip(archive_path, unzipped_path).has_value());

    auto children_fs = fs::recursive_children(unzipped_path);
    for (auto & child : children_fs)
    {
        child = str::replace(child, "unzipped", "origin");
    }
    std::sort(children_fs.begin(), children_fs.end());

    auto origin_fs = fs::recursive_children(origin_path);
    std::sort(origin_fs.begin(), origin_fs.end());

    EXPECT_EQ(origin_fs, children_fs);
}

TEST_F(TestZip, test_list_entries)
{
    sihd::sys::TmpDir tmp_dir;

    const auto test_path = fs::combine(tmp_dir.path(), "data");
    ASSERT_TRUE(fs::make_directories(test_path).has_value());
    ASSERT_TRUE(fs::make_directory(fs::combine(test_path, "subdir")).has_value());
    ASSERT_TRUE(fs::write(fs::combine(test_path, "file1.txt"), "content1").has_value());
    ASSERT_TRUE(fs::write(fs::combine({test_path, "subdir", "file2.txt"}), "content2").has_value());

    const auto archive_path = fs::combine(tmp_dir.path(), "test.zip");
    ASSERT_TRUE(sihd::zip::zip(test_path, archive_path).has_value());

    auto entries = sihd::zip::list_entries(archive_path);
    EXPECT_FALSE(entries.empty());

    bool has_dir = false;
    bool has_file1 = false;
    bool has_file2 = false;
    for (const auto & entry : entries)
    {
        if (entry.find("subdir/") != std::string::npos && entry.back() == '/')
            has_dir = true;
        if (entry.find("file1.txt") != std::string::npos)
            has_file1 = true;
        if (entry.find("file2.txt") != std::string::npos)
            has_file2 = true;
    }
    EXPECT_TRUE(has_dir);
    EXPECT_TRUE(has_file1);
    EXPECT_TRUE(has_file2);
}

TEST_F(TestZip, test_list_entries_nonexistent)
{
    auto entries = sihd::zip::list_entries("/nonexistent/archive.zip");
    EXPECT_TRUE(entries.empty());
}

TEST_F(TestZip, test_unzip_refuses_an_entry_outside_the_destination)
{
    const TmpDir tmp_dir;
    const std::string destination = fs::combine({tmp_dir.path(), "deep", "out"});
    ASSERT_TRUE(fs::make_directories(destination).has_value());

    for (const std::string entry_name : {"../escaped.txt", "kept/../../escaped.txt", "../../escaped.txt"})
    {
        const std::string archive_path = fs::combine(tmp_dir.path(), "archive.zip");
        ASSERT_TRUE(make_archive(archive_path, entry_name));

        const auto extracted = sihd::zip::unzip(archive_path, destination);

        ASSERT_FALSE(extracted.has_value()) << entry_name;
        EXPECT_EQ(extracted.error().code, permission_denied);
        EXPECT_EQ(fs::children(destination), std::vector<std::string> {});
        EXPECT_FALSE(fs::exists(fs::combine({tmp_dir.path(), "deep", "escaped.txt"})));
        EXPECT_FALSE(fs::exists(fs::combine(tmp_dir.path(), "escaped.txt")));
        ASSERT_TRUE(fs::remove_file(archive_path).has_value());
    }
}

TEST_F(TestZip, test_unzip_creates_the_missing_directories_of_an_entry)
{
    const TmpDir tmp_dir;
    const std::string archive_path = fs::combine(tmp_dir.path(), "archive.zip");
    const std::string destination = fs::combine(tmp_dir.path(), "out");
    ASSERT_TRUE(make_archive(archive_path, "one/two/file.txt"));

    const auto extracted = sihd::zip::unzip(archive_path, destination);

    ASSERT_TRUE(extracted.has_value()) << extracted.error().message;
    EXPECT_EQ(fs::read_all(fs::combine({destination, "one", "two", "file.txt"})).value_or(""), "content");
}

TEST_F(TestZip, test_unzip_stops_at_its_limits)
{
    const TmpDir tmp_dir;
    const std::string archive_path = fs::combine(tmp_dir.path(), "archive.zip");
    const std::string destination = fs::combine(tmp_dir.path(), "out");
    {
        ZipFile archive(archive_path);
        ASSERT_TRUE(archive.add_file("a.txt", "12345").has_value());
        ASSERT_TRUE(archive.add_file("b.txt", "12345").has_value());
        ASSERT_TRUE(archive.close().has_value());
    }

    const auto too_large = sihd::zip::unzip(archive_path, destination, {.max_size = 9});
    ASSERT_FALSE(too_large.has_value());
    EXPECT_EQ(too_large.error().code, overflow);
    EXPECT_EQ(too_large.error().message, "entry 'b.txt' exceeds 4 bytes");
    EXPECT_EQ(fs::children(destination), std::vector<std::string> {"a.txt"});

    const auto too_many = sihd::zip::unzip(archive_path, destination, {.max_entries = 1});
    ASSERT_FALSE(too_many.has_value());
    EXPECT_EQ(too_many.error().code, overflow);
    EXPECT_EQ(too_many.error().message, fmt::format("'{}' holds 2 entries, the limit is 1", archive_path));

    EXPECT_TRUE(sihd::zip::unzip(archive_path, destination, {.max_size = 10, .max_entries = 2}).has_value());
    EXPECT_TRUE(sihd::zip::unzip(archive_path, destination, {.max_size = 0, .max_entries = 0}).has_value());
}

TEST_F(TestZip, test_unzip_counts_what_it_writes)
{
    const TmpDir tmp_dir;
    const std::string archive_path = fs::combine(tmp_dir.path(), "archive.zip");
    const std::string destination = fs::combine(tmp_dir.path(), "out");
    const std::string content(96, 'x');
    {
        ZipFile archive(archive_path);
        ASSERT_TRUE(archive.add_file("a.txt", content).has_value());
        ASSERT_TRUE(archive.add_file("b.txt", content).has_value());
        ASSERT_TRUE(archive.close().has_value());
    }
    ASSERT_NO_FATAL_FAILURE(declare_empty_entries(archive_path));

    const auto unzipped = sihd::zip::unzip(archive_path, destination, {.max_size = 100});

    ASSERT_FALSE(unzipped.has_value());
    EXPECT_EQ(unzipped.error().message, "entry 'b.txt' exceeds 4 bytes");
}

TEST_F(TestZip, test_zip_leaves_the_links_out)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "making a link needs a privilege on windows";

    const TmpDir tmp_dir;
    const std::string archived = fs::combine(tmp_dir.path(), "archived");
    const std::string secret = fs::combine(tmp_dir.path(), "secret.txt");
    const std::string archive_path = fs::combine(tmp_dir.path(), "archive.zip");
    ASSERT_TRUE(fs::make_directory(archived).has_value());
    ASSERT_TRUE(fs::write(secret, "secret").has_value());
    ASSERT_TRUE(fs::write(fs::combine(archived, "file.txt"), "content").has_value());
    ASSERT_TRUE(fs::make_file_link(secret, fs::combine(archived, "link_to_secret")).has_value());
    ASSERT_TRUE(fs::make_dir_link(archived, fs::combine(archived, "link_to_parent")).has_value());

    ASSERT_TRUE(sihd::zip::zip(archived, archive_path).has_value());

    EXPECT_EQ(sihd::zip::list_entries(archive_path), (std::vector<std::string> {"archived/", "archived/file.txt"}));
}

TEST_F(TestZip, test_unzip_invalid_archive)
{
    sihd::sys::TmpDir tmp_dir;
    const auto not_zip_path = fs::combine(tmp_dir.path(), "not_a_zip.zip");
    ASSERT_TRUE(fs::write(not_zip_path, "this is not a zip archive").has_value());

    auto res = sihd::zip::unzip(not_zip_path, fs::combine(tmp_dir.path(), "out"));
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code, not_found);
    EXPECT_FALSE(res.error().message.empty());
}

} // namespace test
