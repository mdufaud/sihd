#ifndef __SIHD_GPS_FIX_HPP__
#define __SIHD_GPS_FIX_HPP__

#include <cstdint>
#include <optional>

#include <sihd/util/Timestamp.hpp>

namespace sihd::gps
{

struct Fix
{
        enum class Mode
        {
            none,
            fix_2d,
            fix_3d
        };

        std::optional<sihd::util::Timestamp> utc;
        // signed degrees, north and east positive
        std::optional<double> latitude;
        std::optional<double> longitude;
        // metres above mean sea level
        std::optional<double> altitude;
        // metres per second over ground
        std::optional<double> speed;
        // degrees from true north
        std::optional<double> course;
        std::optional<double> pdop;
        std::optional<double> hdop;
        std::optional<double> vdop;
        std::optional<uint32_t> satellites_used;
        std::optional<uint32_t> satellites_in_view;
        Mode mode = Mode::none;
};

} // namespace sihd::gps

#endif
