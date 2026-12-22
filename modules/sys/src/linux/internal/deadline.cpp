#include "deadline.hpp"

#include <algorithm>
#include <limits>

#include <sihd/util/Clocks.hpp>
#include <sihd/util/time.hpp>

using namespace sihd::util;

namespace sihd::sys::internal
{

Timestamp steady_now()
{
    SteadyClock clock;
    return clock.now();
}

Timestamp deadline_from_now(Duration duration)
{
    return steady_now() + duration;
}

int poll_timeout_ms(Timestamp deadline)
{
    return poll_milliseconds(std::max<Duration>(deadline - steady_now(), Duration(0)));
}

Duration remaining_time(Timestamp begin, Duration timeout)
{
    if (timeout.get() < 0)
        return timeout;
    return std::max(timeout - (steady_now() - begin), Duration(0));
}

int poll_milliseconds(Duration timeout)
{
    if (timeout.get() < 0)
        return -1;
    const int milliseconds = timeout.milliseconds_int();
    // rounded up: a truncated timeout would end early, below a millisecond it would not wait at all
    const bool truncated = timeout.get() % time::milli(1) > 0;
    return truncated && milliseconds < std::numeric_limits<int>::max() ? milliseconds + 1 : milliseconds;
}

std::optional<timespec> realtime_deadline(Timestamp begin, Duration timeout)
{
    const Duration remaining = timeout - (steady_now() - begin);
    if (remaining <= 0)
        return std::nullopt;
    // mq_*/sem_* take an absolute CLOCK_REALTIME deadline
    return time::to_ts(SystemClock().now().get() + remaining.get());
}

} // namespace sihd::sys::internal
