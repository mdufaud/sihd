#include <cstddef>
#include <cstdint>
#include <fuzz_helper.hpp>
#include <string>
#include <string_view>

#include <fmt/format.h>

#include <sihd/gps/NmeaTracker.hpp>
#include <sihd/gps/nmea.hpp>

using namespace sihd::util;
using namespace sihd::gps;

namespace
{

template <typename T>
void check_error(const Result<T> & result)
{
    if (!result.has_value())
        test::fuzz_check(result.error().code == ErrorCode::invalid_argument, "a damaged input is invalid_argument");
}

void check_position(const std::optional<double> & latitude, const std::optional<double> & longitude)
{
    test::fuzz_check(!latitude.has_value() || (*latitude >= -90.0 && *latitude <= 90.0), "latitude in range");
    test::fuzz_check(!longitude.has_value() || (*longitude >= -180.0 && *longitude <= 180.0), "longitude in range");
}

void check_line(NmeaTracker & tracker, std::string_view line)
{
    const test::ExactText exact(line);
    const Result<Sentence> sentence = parse_sentence(exact.view());
    check_error(sentence);
    if (sentence.has_value())
    {
        const Result<Gga> gga = parse_gga(*sentence);
        const Result<Rmc> rmc = parse_rmc(*sentence);
        check_error(gga);
        check_error(rmc);
        check_error(parse_gsa(*sentence));
        check_error(parse_gsv(*sentence));
        if (gga.has_value())
            check_position(gga->latitude, gga->longitude);
        if (rmc.has_value())
            check_position(rmc->latitude, rmc->longitude);
    }

    const Result<bool> closed = tracker.feed(exact.view());
    check_error(closed);
    check_position(tracker.fix().latitude, tracker.fix().longitude);
    test::fuzz_check(tracker.fix().latitude.has_value() == tracker.fix().longitude.has_value(), "a position is a pair");
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const std::string_view input(reinterpret_cast<const char *>(data), size);
    NmeaTracker tracker;
    for (size_t start = 0; start < input.size();)
    {
        const size_t end = input.find('\n', start);
        const std::string_view line = input.substr(start, end == std::string_view::npos ? end : end - start + 1);
        check_line(tracker, line);

        // the same line behind a valid checksum, else mutations rarely reach the field decoders
        const std::string_view body = line.substr(0, line.find_first_of("*\r\n"));
        if (body.starts_with('$'))
        {
            uint8_t checksum = 0;
            for (const char c : body.substr(1))
                checksum ^= static_cast<uint8_t>(c);
            check_line(tracker, fmt::format("{}*{:02X}", body, checksum));
        }
        start += line.size();
    }
    return 0;
}
