#include "LocationReading.hpp"

#include <cmath>
#include <limits>

#include <sihd/sys/os.hpp>

using namespace sihd::util;

namespace sihd::gps
{

namespace
{

std::optional<double> finite_only(const std::optional<double> & value)
{
    if (value.has_value() && std::isfinite(*value))
        return value;
    return std::nullopt;
}

} // namespace

std::optional<Timestamp> ticks_to_utc(int64_t ticks)
{
    // ticks from 1601-01-01 to 1970-01-01
    constexpr int64_t unix_epoch_ticks = 116444736000000000;
    constexpr int64_t nanoseconds_per_tick = 100;
    if (ticks < unix_epoch_ticks
        || ticks - unix_epoch_ticks > std::numeric_limits<int64_t>::max() / nanoseconds_per_tick)
        return std::nullopt;
    return sihd::sys::os::filetime_to_timestamp(static_cast<uint64_t>(ticks));
}

Fix to_fix(const LocationReading & reading)
{
    Fix fix;
    fix.utc = ticks_to_utc(reading.ticks);
    if (!std::isfinite(reading.latitude) || !std::isfinite(reading.longitude))
        return fix;

    fix.latitude = reading.latitude;
    fix.longitude = reading.longitude;
    fix.altitude = finite_only(reading.altitude);
    fix.speed = finite_only(reading.speed);
    fix.course = finite_only(reading.heading);
    fix.mode = fix.altitude.has_value() ? Fix::Mode::fix_3d : Fix::Mode::fix_2d;
    return fix;
}

} // namespace sihd::gps
