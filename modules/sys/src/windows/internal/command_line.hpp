#ifndef __SIHD_SYS_WINDOWS_INTERNAL_COMMAND_LINE_HPP__
#define __SIHD_SYS_WINDOWS_INTERNAL_COMMAND_LINE_HPP__

#include <span>
#include <string>
#include <string_view>

#include <sihd/util/Result.hpp>

namespace sihd::sys::internal
{

std::string command_line(std::span<const std::string_view> args);

// cmd.exe parses the command line of a batch file again: no quoting makes an argument safe there
bool is_batch_file(std::string_view path);

// full path of the program to start, refusing batch files
sihd::util::Result<std::string> program_path(std::string_view program);

} // namespace sihd::sys::internal

#endif
