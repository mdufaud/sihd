#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <fuzz_helper.hpp>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <sihd/sys/TmpDir.hpp>
#include <sihd/util/endian.hpp>
#include <sihd/zip/zip.hpp>

#include <fuzzer/FuzzedDataProvider.h>

using namespace sihd::sys;
using namespace sihd::util;
using namespace sihd::zip;

namespace
{
namespace stdfs = std::filesystem;

constexpr std::string_view canary_content = "untouched";

void put_le(std::string & out, uint64_t value, size_t size)
{
    out.resize(out.size() + size);
    endian::write_le(value, reinterpret_cast<uint8_t *>(out.data()) + out.size() - size, size);
}

uint32_t crc32_of(std::string_view data)
{
    uint32_t crc = 0xffffffff;
    for (const char byte : data)
    {
        crc ^= static_cast<uint8_t>(byte);
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320 & (0u - (crc & 1)));
    }
    return ~crc;
}

// a raw deflate stream of one stored block
std::string deflate_stored(const std::string & data)
{
    std::string out(1, '\x01');
    put_le(out, data.size(), 2);
    put_le(out, ~data.size(), 2);
    return out + data;
}

std::string make_name(FuzzedDataProvider & provider, const stdfs::path & base)
{
    const std::vector<std::string> fragments = {"", ".", "..", "a", "b", "dest", "canary", base.string()};
    std::string name = provider.ConsumeIntegralInRange<int>(0, 3) == 0 ? "/" : "";
    const int count = provider.ConsumeIntegralInRange<int>(1, 5);
    for (int index = 0; index < count; ++index)
    {
        name += fragments[provider.ConsumeIntegralInRange<size_t>(0, fragments.size() - 1)];
        if (index + 1 < count)
            name += "/";
    }
    if (provider.ConsumeIntegralInRange<int>(0, 7) == 0)
        name += "/";
    return name;
}

// hand written so that names, attributes and declared sizes may lie
std::string make_archive(FuzzedDataProvider & provider, const stdfs::path & base)
{
    std::string files;
    std::string directory;
    const int count = provider.ConsumeIntegralInRange<int>(0, 6);
    for (int index = 0; index < count; ++index)
    {
        const std::string name = make_name(provider, base);
        const bool symlink = provider.ConsumeIntegralInRange<int>(0, 7) == 0;
        const bool deflated = provider.ConsumeBool();
        const std::string content = symlink ? base.string() : provider.ConsumeRandomLengthString(96);
        const std::string data = deflated ? deflate_stored(content) : content;
        const bool lie = provider.ConsumeIntegralInRange<int>(0, 3) == 0;
        const uint32_t size = lie ? provider.ConsumeIntegralInRange<uint32_t>(0, 200)
                                  : static_cast<uint32_t>(content.size());
        // unix mode of a link or of a regular file
        const uint32_t mode = symlink ? 0120777 : 0100644;
        const uint32_t crc = crc32_of(content);
        const size_t offset = files.size();

        put_le(files, 0x04034b50, 4);
        put_le(files, 20, 2);
        put_le(files, 0, 2);
        put_le(files, deflated ? 8 : 0, 2);
        put_le(files, 0, 4);
        put_le(files, crc, 4);
        put_le(files, data.size(), 4);
        put_le(files, size, 4);
        put_le(files, name.size(), 2);
        put_le(files, 0, 2);
        files += name + data;

        put_le(directory, 0x02014b50, 4);
        put_le(directory, 0x0314, 2);
        put_le(directory, 20, 2);
        put_le(directory, 0, 2);
        put_le(directory, deflated ? 8 : 0, 2);
        put_le(directory, 0, 4);
        put_le(directory, crc, 4);
        put_le(directory, data.size(), 4);
        put_le(directory, size, 4);
        put_le(directory, name.size(), 2);
        put_le(directory, 0, 2);
        put_le(directory, 0, 2);
        put_le(directory, 0, 2);
        put_le(directory, 0, 2);
        put_le(directory, static_cast<uint64_t>(mode) << 16, 4);
        put_le(directory, offset, 4);
        directory += name;
    }
    std::string archive = files + directory;
    put_le(archive, 0x06054b50, 4);
    put_le(archive, 0, 4);
    put_le(archive, count, 2);
    put_le(archive, count, 2);
    put_le(archive, directory.size(), 4);
    put_le(archive, files.size(), 4);
    put_le(archive, 0, 2);
    return archive;
}

std::string read_file(const stdfs::path & path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void check_destination(const stdfs::path & base, const UnzipOptions & options)
{
    uint64_t size = 0;
    size_t files = 0;
    for (const auto & entry : stdfs::recursive_directory_iterator(base))
    {
        const std::string relative = entry.path().lexically_relative(base).string();
        if (relative == "archive.zip" || relative == "canary" || relative == "dest")
            continue;
        test::fuzz_check(relative.starts_with("dest/"), "nothing is written outside the destination");
        test::fuzz_check(!entry.is_symlink(), "no link is extracted");
        if (entry.is_regular_file())
        {
            size += entry.file_size();
            ++files;
        }
    }
    test::fuzz_check(read_file(base / "canary") == canary_content, "a file outside the destination is not written");
    test::fuzz_check(options.max_size == 0 || size <= options.max_size, "the total size limit is respected");
    test::fuzz_check(options.max_entries == 0 || files <= options.max_entries, "the entry limit is respected");
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    FuzzedDataProvider provider(data, size);
    const TmpDir tmp_dir;
    const stdfs::path base = stdfs::canonical(tmp_dir.path());
    std::ofstream(base / "canary") << canary_content;

    const UnzipOptions options {.max_size = provider.ConsumeIntegralInRange<uint64_t>(1, 256),
                                .max_entries = provider.ConsumeIntegralInRange<size_t>(1, 5)};
    const std::string archive = provider.ConsumeBool() ? make_archive(provider, base)
                                                       : provider.ConsumeRemainingBytesAsString();
    std::ofstream(base / "archive.zip", std::ios::binary) << archive;

    (void)unzip((base / "archive.zip").string(), (base / "dest").string(), options);
    check_destination(base, options);
    return 0;
}
