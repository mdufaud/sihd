#ifndef __SIHD_GPS_NMEA_HPP__
#define __SIHD_GPS_NMEA_HPP__

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <sihd/gps/Fix.hpp>
#include <sihd/util/Duration.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/Timestamp.hpp>

namespace sihd::gps
{

// address of a manufacturer sentence: Sentence::talker of a "$P..." line
inline constexpr std::string_view proprietary_talker = "P";

struct Sentence
{
        // "P" for a proprietary sentence, `type` is then the rest of the address
        std::string talker;
        std::string type;
        std::vector<std::string> fields;
};

struct Gga
{
        // time of day, 86400 s or more during a leap second
        std::optional<sihd::util::Duration> time;
        // signed degrees, north and east positive
        std::optional<double> latitude;
        std::optional<double> longitude;
        // 0 no fix, 1 GPS, 2 DGPS, 3 PPS, 4 RTK, 5 float RTK, 6 estimated, 7 manual, 8 simulation
        std::optional<uint8_t> quality;
        std::optional<uint32_t> satellites_used;
        std::optional<double> hdop;
        // metres above mean sea level
        std::optional<double> altitude;
};

struct Rmc
{
        // time of day
        std::optional<sihd::util::Duration> time;
        // status A is true, V (receiver warning) is false
        std::optional<bool> valid;
        // signed degrees, north and east positive
        std::optional<double> latitude;
        std::optional<double> longitude;
        // metres per second over ground
        std::optional<double> speed;
        // degrees from true north
        std::optional<double> course;
        // midnight UTC
        std::optional<sihd::util::Timestamp> date;
};

struct Gsa
{
        std::optional<Fix::Mode> mode;
        // identifiers of the satellites used in the solution
        std::vector<uint16_t> satellites;
        std::optional<double> pdop;
        std::optional<double> hdop;
        std::optional<double> vdop;
};

struct Gsv
{
        struct Satellite
        {
                uint16_t id = 0;
                // degrees
                std::optional<int16_t> elevation;
                std::optional<uint16_t> azimuth;
                // dB-Hz, empty when the satellite is not tracked
                std::optional<uint8_t> snr;
        };

        uint8_t message_count = 0;
        // 1 to message_count
        uint8_t message_number = 0;
        std::optional<uint32_t> satellites_in_view;
        std::vector<Satellite> satellites;
};

// one line, with or without its end of line; a checksum is optional but checked when present
sihd::util::Result<Sentence> parse_sentence(std::string_view line);

// invalid_argument on another sentence type or a malformed field, extra trailing fields are ignored
sihd::util::Result<Gga> parse_gga(const Sentence & sentence);
sihd::util::Result<Rmc> parse_rmc(const Sentence & sentence);
sihd::util::Result<Gsa> parse_gsa(const Sentence & sentence);
sihd::util::Result<Gsv> parse_gsv(const Sentence & sentence);

} // namespace sihd::gps

#endif
