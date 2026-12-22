#ifndef __SIHD_ZIP_ZIP_HPP__
#define __SIHD_ZIP_ZIP_HPP__

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <sihd/util/Result.hpp>

namespace sihd::zip
{

// 0 disables a limit
struct UnzipOptions
{
        // bytes written for the whole archive
        uint64_t max_size = 4ULL * 1024 * 1024 * 1024;
        size_t max_entries = 100000;
};

std::vector<std::string> list_entries(const std::string & archive_path);

sihd::util::Result<void> zip(const std::string & root_dir_path, const std::string & archive_path);

// permission_denied for an entry outside unzip_file_path, overflow past a limit: the entries before it stay extracted
sihd::util::Result<void>
    unzip(const std::string & archive_path, const std::string & unzip_file_path, const UnzipOptions & options = {});

} // namespace sihd::zip

#endif