#include <algorithm>
#include <filesystem>

#include <fmt/format.h>

#include <sihd/sys/PathManager.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/Splitter.hpp>
#include <sihd/util/container.hpp>

using sihd::util::Error;
using enum sihd::util::ErrorCode;

using namespace sihd::util;

namespace sihd::sys
{

namespace
{

std::filesystem::perms mode_from_str(std::string_view mode)
{
    std::filesystem::perms ret = std::filesystem::perms::none;

    size_t i = 0;
    while (i < mode.size())
    {
        if (mode[i] == 'r')
            ret |= std::filesystem::perms::owner_read;
        else if (mode[i] == 'w')
            ret |= std::filesystem::perms::owner_write;
        else if (mode[i] == 'x')
            ret |= std::filesystem::perms::owner_exec;
        ++i;
    }

    return ret;
}

bool check_if_match(std::string_view path, std::string_view search, std::string_view mode_str, std::string & result_str)
{
    bool ret = false;
    std::filesystem::perms mode = mode_from_str(mode_str);
    // a rooted search replaces the base and a leading '..' leaves it: refused, links are followed
    const std::filesystem::path relative = std::filesystem::path(search).lexically_normal();
    if (relative.has_root_path() || (!relative.empty() && *relative.begin() == ".."))
        return false;
    std::string path_to_search = (std::filesystem::path(path) / relative).string();
    std::error_code ec;
    if (std::filesystem::exists(path_to_search, ec))
    {
        if (mode != std::filesystem::perms::none)
        {
            std::filesystem::perms file_perms = std::filesystem::status(path_to_search, ec).permissions();
            ret = !ec && (file_perms & mode) != std::filesystem::perms::none;
        }
        else
        {
            ret = true;
        }
    }
    if (ret)
    {
        result_str = std::move(path_to_search);
    }
    return ret;
}

} // namespace

PathManager::PathManager() = default;

std::vector<std::string> PathManager::find_all(std::string_view search, std::string_view mode_str) const
{
    std::vector<std::string> ret;
    std::lock_guard lock(_mutex);
    for (const std::string & path : _path_lst)
    {
        std::string result_str;
        if (check_if_match(path, search, mode_str, result_str))
            ret.emplace_back(std::move(result_str));
    }
    return ret;
}

std::string PathManager::find(std::string_view search, std::string_view mode_str) const
{
    std::lock_guard lock(_mutex);
    std::string result_str;
    for (const auto & path : _path_lst)
    {
        if (check_if_match(path, search, mode_str, result_str))
            return result_str;
    }
    return "";
}

void PathManager::push_back(std::string_view path_item)
{
    std::lock_guard lock(_mutex);
    if (!container::contains(_path_lst, path_item))
        _path_lst.emplace_back(path_item);
}

void PathManager::push_front(std::string_view path_item)
{
    std::lock_guard lock(_mutex);
    if (!container::contains(_path_lst, path_item))
        _path_lst.emplace(_path_lst.begin(), path_item);
}

Result<void> PathManager::remove(std::string_view path_item)
{
    std::lock_guard lock(_mutex);
    auto it = std::remove(_path_lst.begin(), _path_lst.end(), path_item);
    if (it == _path_lst.end())
    {
        return std::unexpected(Error(not_found, "path '{}' not in list", path_item));
    }
    _path_lst.erase(it);
    return {};
}

void PathManager::clear()
{
    std::lock_guard lock(_mutex);
    _path_lst.clear();
}

} // namespace sihd::sys