#include <limits>

#include <sihd/sys/fs.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/zip/ZipFile.hpp>
#include <sihd/zip/zip.hpp>

using enum sihd::util::ErrorCode;
using namespace sihd::util;
using namespace sihd::sys;

namespace sihd::zip
{

SIHD_LOGGER;

std::vector<std::string> list_entries(const std::string & archive_path)
{
    constexpr bool read_only = true;
    constexpr bool do_strict_checks = true;
    std::vector<std::string> ret;

    ZipFile zip(archive_path, read_only, do_strict_checks);

    if (!zip.is_open())
        return ret;

    for (;;)
    {
        auto next = zip.read_next_entry();
        if (SIHD_UNEXPECTED_LOG(next))
            break;
        if (!next.value())
            break;
        ret.emplace_back(zip.entry_name());
    }

    return ret;
}

Result<void> zip(const std::string & root_dir_path, const std::string & archive_path)
{
    constexpr bool read_only = false;
    constexpr bool do_strict_checks = true;

    ZipFile zip;
    auto opened = zip.open(archive_path, read_only, do_strict_checks);
    SIHD_UNEXPECTED_RETURN(opened);

    auto added = zip.add_from_fs(fs::filename(root_dir_path), root_dir_path);
    SIHD_UNEXPECTED_RETURN(added);

    return zip.close();
}

Result<void> unzip(const std::string & archive_path, const std::string & unzip_file_path, const UnzipOptions & options)
{
    constexpr bool read_only = true;
    constexpr bool do_strict_checks = true;

    ZipFile zip;
    auto opened = zip.open(archive_path, read_only, do_strict_checks);
    SIHD_UNEXPECTED_RETURN(opened);

    const auto entries = static_cast<size_t>(zip.count_original_entries());
    if (options.max_entries > 0 && entries > options.max_entries)
        return std::unexpected(
            Error(overflow, "'{}' holds {} entries, the limit is {}", archive_path, entries, options.max_entries));

    auto dir = fs::make_directory(unzip_file_path, 0750);
    SIHD_UNEXPECTED_RETURN(dir);

    uint64_t size_left = options.max_size > 0 ? options.max_size : std::numeric_limits<uint64_t>::max();
    for (;;)
    {
        auto next = zip.read_next_entry();
        SIHD_UNEXPECTED_RETURN(next);
        if (!next.value())
            break;

        const auto path = fs::jail(unzip_file_path, zip.entry_name());
        SIHD_UNEXPECTED_RETURN(path);
        // an archive is not required to hold an entry for each directory
        auto parent = fs::make_directories(fs::parent(*path), 0750);
        SIHD_UNEXPECTED_RETURN(parent);

        auto dumped = zip.dump_entry_to_fs(*path, "", size_left);
        SIHD_UNEXPECTED_RETURN(dumped);
        if (zip.is_entry_directory())
            continue;
        // the size an entry declares can be a lie
        const auto written = fs::file_size(*path);
        SIHD_UNEXPECTED_RETURN(written);
        size_left -= *written;
    }

    return {};
}

} // namespace sihd::zip
