#include "command_line.hpp"

#include <windows.h>

#include <array>

#include <sihd/sys/env.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/program.hpp>
#include <sihd/util/str.hpp>

using enum sihd::util::ErrorCode;
using namespace sihd::util;

namespace sihd::sys::internal
{

namespace
{

// the order of CreateProcess without the current directory nor the relative entries of PATH
std::string search_directories()
{
    std::string directories = fs::parent(program::path()) + ";";
    std::array<char, MAX_PATH + 1> system_dir {};
    if (GetSystemDirectoryA(system_dir.data(), static_cast<UINT>(system_dir.size())) != 0)
        directories.append(system_dir.data()).append(";");
    if (GetWindowsDirectoryA(system_dir.data(), static_cast<UINT>(system_dir.size())) != 0)
        directories.append(system_dir.data()).append(";");

    const std::string path = env::get("PATH").value_or("");
    size_t begin = 0;
    while (begin < path.size())
    {
        size_t end = path.find(';', begin);
        if (end == std::string::npos)
            end = path.size();
        std::string_view entry = std::string_view(path).substr(begin, end - begin);
        begin = end + 1;

        if (entry.size() > 1 && entry.front() == '"' && entry.back() == '"')
            entry = entry.substr(1, entry.size() - 2);
        const bool unc = entry.starts_with("\\\\") || entry.starts_with("//");
        const bool drive = entry.size() > 2 && entry[1] == ':' && (entry[2] == '\\' || entry[2] == '/');
        if (unc || drive)
            directories.append(entry).append(";");
    }
    return directories;
}

} // namespace

bool is_batch_file(std::string_view path)
{
    // windows drops the trailing dots and spaces of a file name
    const size_t last = path.find_last_not_of(". ");
    const std::string name = str::to_lower_copy(path.substr(0, last == std::string_view::npos ? 0 : last + 1));
    return name.ends_with(".bat") || name.ends_with(".cmd");
}

Result<std::string> program_path(std::string_view program)
{
    std::string path(program);

    if (path.find_first_of("\\/:") != std::string::npos)
    {
        // as CreateProcess does when it parses a command line
        const size_t filename = path.find_last_of("\\/:") + 1;
        if (path.find('.', filename) == std::string::npos)
            path += ".exe";
    }
    else
    {
        const std::string directories = search_directories();
        std::array<char, 32768> found {};
        const DWORD size = SearchPathA(directories.c_str(),
                                       path.c_str(),
                                       ".exe",
                                       static_cast<DWORD>(found.size()),
                                       found.data(),
                                       nullptr);
        if (size == 0 || size >= found.size())
            return std::unexpected(Error(not_found, "program '{}' not found", program));
        path.assign(found.data(), size);
    }

    if (is_batch_file(program) || is_batch_file(path))
        return std::unexpected(Error(invalid_argument, "batch file '{}' is refused", program));
    return path;
}

std::string command_line(std::span<const std::string_view> args)
{
    std::string line;
    for (std::string_view arg : args)
    {
        if (!line.empty())
            line += ' ';
        if (!arg.empty() && arg.find_first_of(" \t\"") == std::string_view::npos)
        {
            line += arg;
            continue;
        }

        line += '"';
        size_t backslashes = 0;
        for (char c : arg)
        {
            if (c == '\\')
                ++backslashes;
            else
            {
                line.append(c == '"' ? backslashes * 2 + 1 : backslashes, '\\');
                line += c;
                backslashes = 0;
            }
        }
        line.append(backslashes * 2, '\\');
        line += '"';
    }
    return line;
}

} // namespace sihd::sys::internal
