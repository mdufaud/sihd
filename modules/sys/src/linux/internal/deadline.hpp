#ifndef __SIHD_SYS_LINUX_DEADLINE_HPP__
#define __SIHD_SYS_LINUX_DEADLINE_HPP__

#include <time.h>

#include <optional>

#include <sihd/util/Duration.hpp>
#include <sihd/util/Timestamp.hpp>

namespace sihd::sys::internal
{

sihd::util::Timestamp steady_now();

sihd::util::Timestamp deadline_from_now(sihd::util::Duration duration);

int poll_timeout_ms(sihd::util::Timestamp deadline);

// a negative timeout waits forever: it stays as it is, poll takes -1
sihd::util::Duration remaining_time(sihd::util::Timestamp begin, sihd::util::Duration timeout);
int poll_milliseconds(sihd::util::Duration timeout);

std::optional<timespec> realtime_deadline(sihd::util::Timestamp begin, sihd::util::Duration timeout);

} // namespace sihd::sys::internal

#endif
