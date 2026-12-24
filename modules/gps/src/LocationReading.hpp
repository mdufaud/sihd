#ifndef __SIHD_GPS_LOCATIONREADING_HPP__
#define __SIHD_GPS_LOCATIONREADING_HPP__

#include <cstdint>
#include <optional>

#include <sihd/gps/Fix.hpp>
#include <sihd/util/Timestamp.hpp>

namespace sihd::gps
{

struct LocationReading
{
        double latitude = 0.0;
        double longitude = 0.0;
        std::optional<double> altitude;
        std::optional<double> speed;
        std::optional<double> heading;
        // 100 nanoseconds since 1601-01-01 UTC
        int64_t ticks = 0;
};

// empty before 1970 or past what nanoseconds hold
std::optional<sihd::util::Timestamp> ticks_to_utc(int64_t ticks);

// NaN values are absent ones
Fix to_fix(const LocationReading & reading);

} // namespace sihd::gps

#endif
