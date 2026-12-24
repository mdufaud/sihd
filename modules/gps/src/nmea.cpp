#include <algorithm>
#include <chrono>
#include <ctime>

#include <sihd/gps/nmea.hpp>
#include <sihd/util/str.hpp>
#include <sihd/util/time.hpp>

using namespace sihd::util;

namespace sihd::gps
{

namespace
{

constexpr char start_delimiter = '$';
constexpr char checksum_delimiter = '*';
constexpr size_t checksum_digits = 2;
constexpr size_t talker_size = 2;
constexpr size_t address_size = 5;

constexpr size_t gga_min_fields = 14;
constexpr size_t rmc_min_fields = 11;
constexpr size_t gsa_min_fields = 17;
constexpr size_t gsv_min_fields = 3;

constexpr size_t gga_time = 0;
constexpr size_t gga_latitude = 1;
constexpr size_t gga_latitude_hemisphere = 2;
constexpr size_t gga_longitude = 3;
constexpr size_t gga_longitude_hemisphere = 4;
constexpr size_t gga_quality = 5;
constexpr size_t gga_satellites_used = 6;
constexpr size_t gga_hdop = 7;
constexpr size_t gga_altitude = 8;
constexpr size_t gga_altitude_unit = 9;

constexpr size_t rmc_time = 0;
constexpr size_t rmc_status = 1;
constexpr size_t rmc_latitude = 2;
constexpr size_t rmc_latitude_hemisphere = 3;
constexpr size_t rmc_longitude = 4;
constexpr size_t rmc_longitude_hemisphere = 5;
constexpr size_t rmc_speed = 6;
constexpr size_t rmc_course = 7;
constexpr size_t rmc_date = 8;

constexpr size_t gsv_message_count = 0;
constexpr size_t gsv_message_number = 1;
constexpr size_t gsv_satellites_in_view = 2;

constexpr size_t gsa_mode = 1;
constexpr size_t gsa_first_satellite = 2;
constexpr size_t gsa_satellite_count = 12;
constexpr size_t gsv_first_satellite = 3;
constexpr size_t gsv_satellite_fields = 4;

constexpr size_t latitude_degree_digits = 2;
constexpr size_t longitude_degree_digits = 3;
constexpr size_t minute_digits = 2;
constexpr size_t time_digits = 6;
constexpr size_t date_digits = 6;
constexpr size_t millisecond_digits = 3;

constexpr int year_pivot = 80;
constexpr uint32_t max_quality = 8;
constexpr uint32_t max_satellite_id = 999;
constexpr uint32_t max_satellite_count = 999;
constexpr uint32_t max_message_count = 9;
constexpr uint32_t max_elevation = 90;
constexpr uint32_t max_azimuth = 360;
constexpr uint32_t max_snr = 99;
constexpr double max_course = 360.0;

constexpr double metres_per_nautical_mile = 1852.0;
constexpr double seconds_per_hour = 3600.0;

std::unexpected<Error> invalid(std::string_view what, std::string_view value)
{
    return std::unexpected(Error(ErrorCode::invalid_argument, "bad NMEA {}: '{}'", what, str::escape_control(value)));
}

bool is_digits(std::string_view text)
{
    return !text.empty() && std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; });
}

bool is_address(std::string_view text)
{
    return std::ranges::all_of(text, [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); });
}

Result<uint32_t> to_integer(std::string_view text, uint32_t max, std::string_view what)
{
    if (!is_digits(text))
        return invalid(what, text);
    const Result<uint32_t> value = str::convert_from_string<uint32_t>(text);
    if (!value.has_value() || *value > max)
        return invalid(what, text);
    return *value;
}

// digits with an optional fraction: no sign, exponent, hexadecimal, inf nor nan
Result<double> to_decimal(std::string_view text, std::string_view what)
{
    const size_t dot = text.find('.');
    const std::string_view integer = text.substr(0, dot);
    const std::string_view fraction = dot == std::string_view::npos ? std::string_view() : text.substr(dot + 1);
    if (!is_digits(integer) || (!fraction.empty() && !is_digits(fraction)))
        return invalid(what, text);
    const Result<double> value = str::to_double(text);
    if (!value.has_value())
        return invalid(what, text);
    return *value;
}

template <typename T>
Result<std::optional<T>> optional_integer(std::string_view text, uint32_t max, std::string_view what)
{
    if (text.empty())
        return std::nullopt;
    const Result<uint32_t> value = to_integer(text, max, what);
    SIHD_UNEXPECTED_RETURN(value);
    return static_cast<T>(*value);
}

Result<std::optional<double>> optional_decimal(std::string_view text, std::string_view what)
{
    if (text.empty())
        return std::nullopt;
    const Result<double> value = to_decimal(text, what);
    SIHD_UNEXPECTED_RETURN(value);
    return *value;
}

Result<std::optional<double>> optional_signed_decimal(std::string_view text, std::string_view what)
{
    const bool negative = text.starts_with('-');
    if (text.empty())
        return std::nullopt;
    const Result<double> value = to_decimal(text.substr(negative ? 1 : 0), what);
    SIHD_UNEXPECTED_RETURN(value);
    return negative ? -*value : *value;
}

Result<std::optional<int16_t>> optional_elevation(std::string_view text)
{
    const bool negative = text.starts_with('-');
    if (text.empty())
        return std::nullopt;
    const Result<uint32_t> value = to_integer(text.substr(negative ? 1 : 0), max_elevation, "elevation");
    SIHD_UNEXPECTED_RETURN(value);
    return static_cast<int16_t>(negative ? -static_cast<int>(*value) : static_cast<int>(*value));
}

Result<std::optional<double>> parse_angle(std::string_view text,
                                          std::string_view hemisphere,
                                          size_t degree_digits,
                                          std::string_view hemispheres,
                                          std::string_view what)
{
    if (text.empty() && hemisphere.empty())
        return std::nullopt;
    if (hemisphere.size() != 1 || hemispheres.find(hemisphere.front()) == std::string_view::npos)
        return invalid(what, hemisphere);
    if (std::min(text.find('.'), text.size()) != degree_digits + minute_digits)
        return invalid(what, text);

    const uint32_t max_degrees = degree_digits == latitude_degree_digits ? 90 : 180;
    const Result<uint32_t> degrees = to_integer(text.substr(0, degree_digits), max_degrees, what);
    SIHD_UNEXPECTED_RETURN(degrees);
    const Result<double> minutes = to_decimal(text.substr(degree_digits), what);
    SIHD_UNEXPECTED_RETURN(minutes);

    const double angle = *degrees + *minutes / 60.0;
    if (*minutes >= 60.0 || angle > max_degrees)
        return invalid(what, text);
    return hemisphere.front() == hemispheres.front() ? angle : -angle;
}

Result<std::optional<double>> parse_latitude(std::string_view text, std::string_view hemisphere)
{
    return parse_angle(text, hemisphere, latitude_degree_digits, "NS", "latitude");
}

Result<std::optional<double>> parse_longitude(std::string_view text, std::string_view hemisphere)
{
    return parse_angle(text, hemisphere, longitude_degree_digits, "EW", "longitude");
}

Result<std::optional<Duration>> parse_time(std::string_view text)
{
    if (text.empty())
        return std::nullopt;
    if (std::min(text.find('.'), text.size()) != time_digits || !to_decimal(text, "time").has_value())
        return invalid("time", text);

    const Result<uint32_t> hour = to_integer(text.substr(0, 2), 23, "hour");
    SIHD_UNEXPECTED_RETURN(hour);
    const Result<uint32_t> minute = to_integer(text.substr(2, 2), 59, "minute");
    SIHD_UNEXPECTED_RETURN(minute);
    // 60 is a leap second
    const Result<uint32_t> second = to_integer(text.substr(4, 2), 60, "second");
    SIHD_UNEXPECTED_RETURN(second);

    uint32_t millisecond = 0;
    for (size_t i = 0; i < millisecond_digits; ++i)
    {
        const size_t position = time_digits + 1 + i;
        millisecond = millisecond * 10 + (position < text.size() ? text[position] - '0' : 0);
    }
    return Duration(time::hours(*hour) + time::minutes(*minute) + time::seconds(*second)
                    + time::milliseconds(millisecond));
}

Result<std::optional<Timestamp>> parse_date(std::string_view text)
{
    if (text.empty())
        return std::nullopt;
    if (text.size() != date_digits || !is_digits(text))
        return invalid("date", text);

    const unsigned day = (text[0] - '0') * 10 + (text[1] - '0');
    const unsigned month = (text[2] - '0') * 10 + (text[3] - '0');
    const int short_year = (text[4] - '0') * 10 + (text[5] - '0');
    const int year = short_year + (short_year >= year_pivot ? 1900 : 2000);
    const std::chrono::year_month_day date {std::chrono::year(year), std::chrono::month(month), std::chrono::day(day)};
    if (!date.ok())
        return invalid("date", text);

    struct tm calendar = {};
    calendar.tm_year = year - 1900;
    calendar.tm_mon = static_cast<int>(month) - 1;
    calendar.tm_mday = static_cast<int>(day);
    return Timestamp(time::tm(calendar));
}

Result<std::optional<double>> parse_speed(std::string_view knots)
{
    const Result<std::optional<double>> speed = optional_decimal(knots, "speed");
    SIHD_UNEXPECTED_RETURN(speed);
    if (!speed->has_value())
        return std::nullopt;
    return **speed * metres_per_nautical_mile / seconds_per_hour;
}

Result<std::optional<double>> parse_course(std::string_view text)
{
    const Result<std::optional<double>> course = optional_decimal(text, "course");
    SIHD_UNEXPECTED_RETURN(course);
    if (course->value_or(0.0) > max_course)
        return invalid("course", text);
    return *course;
}

Result<void> check_sentence(const Sentence & sentence, std::string_view type, size_t min_fields)
{
    if (sentence.talker == proprietary_talker || sentence.type != type)
        return invalid("sentence type", sentence.talker + sentence.type);
    if (sentence.fields.size() < min_fields)
        return invalid("field count", sentence.talker + sentence.type);
    return {};
}

} // namespace

#define SIHD_GPS_FIELD(target, call)                                                                                   \
    {                                                                                                                  \
        auto field = call;                                                                                             \
        SIHD_UNEXPECTED_RETURN(field);                                                                                 \
        target = *field;                                                                                               \
    }

Result<Sentence> parse_sentence(std::string_view line)
{
    std::string_view body = line;
    if (body.ends_with('\n'))
        body.remove_suffix(1);
    if (body.ends_with('\r'))
        body.remove_suffix(1);
    if (!body.starts_with(start_delimiter))
        return invalid("start of sentence", line);
    body.remove_prefix(1);

    const size_t star = body.find(checksum_delimiter);
    const std::string_view data = body.substr(0, star);
    uint8_t checksum = 0;
    for (const char c : data)
    {
        if (c < ' ' || c > '~' || c == start_delimiter)
            return invalid("character", line);
        checksum ^= static_cast<uint8_t>(c);
    }
    if (star != std::string_view::npos)
    {
        const std::string_view digits = body.substr(star + 1);
        if (digits.size() != checksum_digits || str::hex_digit(digits[0]) < 0 || str::hex_digit(digits[1]) < 0
            || str::hex_digit(digits[0]) * 16 + str::hex_digit(digits[1]) != checksum)
            return invalid("checksum", digits);
    }

    const std::string_view address = data.substr(0, data.find(','));
    const bool proprietary = address.starts_with(proprietary_talker);
    if (!is_address(address) || (proprietary ? address.size() < 2 : address.size() != address_size))
        return invalid("address", address);

    const size_t type_start = proprietary ? proprietary_talker.size() : talker_size;
    Sentence sentence;
    sentence.talker = address.substr(0, type_start);
    sentence.type = address.substr(type_start);
    // Splitter loses a leading empty field
    for (size_t comma = address.size(); comma < data.size();)
    {
        const size_t end = std::min(data.find(',', comma + 1), data.size());
        sentence.fields.emplace_back(data.substr(comma + 1, end - comma - 1));
        comma = end;
    }
    return sentence;
}

Result<Gga> parse_gga(const Sentence & sentence)
{
    const Result<void> checked = check_sentence(sentence, "GGA", gga_min_fields);
    SIHD_UNEXPECTED_RETURN(checked);
    const std::vector<std::string> & fields = sentence.fields;

    Gga gga;
    SIHD_GPS_FIELD(gga.time, parse_time(fields[gga_time]));
    SIHD_GPS_FIELD(gga.latitude, parse_latitude(fields[gga_latitude], fields[gga_latitude_hemisphere]));
    SIHD_GPS_FIELD(gga.longitude, parse_longitude(fields[gga_longitude], fields[gga_longitude_hemisphere]));
    SIHD_GPS_FIELD(gga.quality, optional_integer<uint8_t>(fields[gga_quality], max_quality, "quality"));
    SIHD_GPS_FIELD(gga.satellites_used,
                   optional_integer<uint32_t>(fields[gga_satellites_used], max_satellite_count, "satellite count"));
    SIHD_GPS_FIELD(gga.hdop, optional_decimal(fields[gga_hdop], "hdop"));
    SIHD_GPS_FIELD(gga.altitude, optional_signed_decimal(fields[gga_altitude], "altitude"));
    if (!fields[gga_altitude_unit].empty() && fields[gga_altitude_unit] != "M")
        return invalid("altitude unit", fields[gga_altitude_unit]);
    return gga;
}

Result<Rmc> parse_rmc(const Sentence & sentence)
{
    const Result<void> checked = check_sentence(sentence, "RMC", rmc_min_fields);
    SIHD_UNEXPECTED_RETURN(checked);
    const std::vector<std::string> & fields = sentence.fields;

    Rmc rmc;
    SIHD_GPS_FIELD(rmc.time, parse_time(fields[rmc_time]));
    if (fields[rmc_status] == "A" || fields[rmc_status] == "V")
        rmc.valid = fields[rmc_status] == "A";
    else if (!fields[rmc_status].empty())
        return invalid("status", fields[rmc_status]);
    SIHD_GPS_FIELD(rmc.latitude, parse_latitude(fields[rmc_latitude], fields[rmc_latitude_hemisphere]));
    SIHD_GPS_FIELD(rmc.longitude, parse_longitude(fields[rmc_longitude], fields[rmc_longitude_hemisphere]));
    SIHD_GPS_FIELD(rmc.speed, parse_speed(fields[rmc_speed]));
    SIHD_GPS_FIELD(rmc.course, parse_course(fields[rmc_course]));
    SIHD_GPS_FIELD(rmc.date, parse_date(fields[rmc_date]));
    return rmc;
}

Result<Gsa> parse_gsa(const Sentence & sentence)
{
    const Result<void> checked = check_sentence(sentence, "GSA", gsa_min_fields);
    SIHD_UNEXPECTED_RETURN(checked);
    const std::vector<std::string> & fields = sentence.fields;

    Gsa gsa;
    if (fields[gsa_mode] == "1")
        gsa.mode = Fix::Mode::none;
    else if (fields[gsa_mode] == "2")
        gsa.mode = Fix::Mode::fix_2d;
    else if (fields[gsa_mode] == "3")
        gsa.mode = Fix::Mode::fix_3d;
    else if (!fields[gsa_mode].empty())
        return invalid("fix mode", fields[gsa_mode]);
    for (size_t i = gsa_first_satellite; i < gsa_first_satellite + gsa_satellite_count; ++i)
    {
        if (fields[i].empty())
            continue;
        const Result<uint32_t> id = to_integer(fields[i], max_satellite_id, "satellite id");
        SIHD_UNEXPECTED_RETURN(id);
        gsa.satellites.push_back(static_cast<uint16_t>(*id));
    }

    const size_t dop = gsa_first_satellite + gsa_satellite_count;
    SIHD_GPS_FIELD(gsa.pdop, optional_decimal(fields[dop], "pdop"));
    SIHD_GPS_FIELD(gsa.hdop, optional_decimal(fields[dop + 1], "hdop"));
    SIHD_GPS_FIELD(gsa.vdop, optional_decimal(fields[dop + 2], "vdop"));
    return gsa;
}

Result<Gsv> parse_gsv(const Sentence & sentence)
{
    const Result<void> checked = check_sentence(sentence, "GSV", gsv_min_fields);
    SIHD_UNEXPECTED_RETURN(checked);
    const std::vector<std::string> & fields = sentence.fields;

    const Result<uint32_t> count = to_integer(fields[gsv_message_count], max_message_count, "message count");
    SIHD_UNEXPECTED_RETURN(count);
    const Result<uint32_t> number = to_integer(fields[gsv_message_number], *count, "message number");
    SIHD_UNEXPECTED_RETURN(number);
    if (*number == 0)
        return invalid("message number", fields[gsv_message_number]);

    Gsv gsv;
    gsv.message_count = static_cast<uint8_t>(*count);
    gsv.message_number = static_cast<uint8_t>(*number);
    SIHD_GPS_FIELD(gsv.satellites_in_view,
                   optional_integer<uint32_t>(fields[gsv_satellites_in_view], max_satellite_count, "satellite count"));
    // whole groups only: what is left is the NMEA 4.11 signal id
    for (size_t i = gsv_first_satellite; i + gsv_satellite_fields <= fields.size(); i += gsv_satellite_fields)
    {
        if (fields[i].empty())
            continue;
        const Result<uint32_t> id = to_integer(fields[i], max_satellite_id, "satellite id");
        SIHD_UNEXPECTED_RETURN(id);

        Gsv::Satellite satellite;
        satellite.id = static_cast<uint16_t>(*id);
        SIHD_GPS_FIELD(satellite.elevation, optional_elevation(fields[i + 1]));
        SIHD_GPS_FIELD(satellite.azimuth, optional_integer<uint16_t>(fields[i + 2], max_azimuth, "azimuth"));
        SIHD_GPS_FIELD(satellite.snr, optional_integer<uint8_t>(fields[i + 3], max_snr, "snr"));
        gsv.satellites.push_back(satellite);
    }
    return gsv;
}

#undef SIHD_GPS_FIELD

} // namespace sihd::gps
