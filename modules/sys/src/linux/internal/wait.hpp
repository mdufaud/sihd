#ifndef __SIHD_SYS_LINUX_INTERNAL_WAIT_HPP__
#define __SIHD_SYS_LINUX_INTERNAL_WAIT_HPP__

#include <sihd/util/Duration.hpp>
#include <sihd/util/Result.hpp>

namespace sihd::sys::internal
{

// a negative timeout waits forever, a hang up counts as ready: the next read or write tells
sihd::util::Result<void> wait_readable(int fd, sihd::util::Duration timeout);
sihd::util::Result<void> wait_writable(int fd, sihd::util::Duration timeout);

} // namespace sihd::sys::internal

#endif
