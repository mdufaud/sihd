#ifndef __SIHD_SYS_LINUX_CHILD_STDERR_HPP__
#define __SIHD_SYS_LINUX_CHILD_STDERR_HPP__

#include <string_view>

namespace sihd::sys::internal
{

// forked child: the logger may be locked by another thread of the parent, write(2) only
void child_write_stderr(std::string_view message);

// no allocation either: the errno number is formatted on the stack
void child_write_stderr_errno(std::string_view message, int err);

} // namespace sihd::sys::internal

#endif
