#ifndef __SIHD_GPS_NMEA_TEST_HELPERS_HPP__
#define __SIHD_GPS_NMEA_TEST_HELPERS_HPP__

#include <cstdint>
#include <string>
#include <string_view>

#include <fmt/format.h>

#include <sihd/util/Timestamp.hpp>

namespace test
{

// "$<body>*hh\r\n", hh being the XOR of the body bytes
inline std::string nmea(std::string_view body)
{
    uint8_t checksum = 0;
    for (const char c : body)
        checksum ^= static_cast<uint8_t>(c);
    return fmt::format("${}*{:02X}\r\n", body, checksum);
}

inline sihd::util::Duration day_time(int hour, int minute, int second, int millisecond = 0)
{
    namespace time = sihd::util::time;
    return sihd::util::Duration(time::hours(hour) + time::minutes(minute) + time::seconds(second)
                                + time::milliseconds(millisecond));
}

// midnight UTC: Timestamp(Calendar) reads local time
inline sihd::util::Timestamp utc_day(int year, int month, int day)
{
    struct tm calendar = {};
    calendar.tm_year = year - 1900;
    calendar.tm_mon = month - 1;
    calendar.tm_mday = day;
    return sihd::util::Timestamp(sihd::util::time::tm(calendar));
}

inline double degrees(int whole, double minutes)
{
    return whole + minutes / 60.0;
}

inline double metres_per_second(double knots)
{
    return knots * 1852.0 / 3600.0;
}

} // namespace test

#endif
