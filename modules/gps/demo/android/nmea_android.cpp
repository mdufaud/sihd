#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

#include <fmt/format.h>

#include <sihd/gps/NmeaTracker.hpp>
#include <sihd/sys/App.hpp>
#include <sihd/sys/LineReader.hpp>
#include <sihd/util/Array.hpp>
#include <sihd/util/Result.hpp>

using namespace sihd::util;
using namespace sihd::gps;

namespace
{

std::string format_value(const std::optional<double> & value, int decimals)
{
    return value.has_value() ? fmt::format("{:.{}f}", *value, decimals) : std::string("-");
}

std::string format_count(const std::optional<uint32_t> & count)
{
    return count.has_value() ? fmt::format("{}", *count) : std::string("-");
}

void print_fix(const Fix & fix)
{
    const char *mode = "none";
    if (fix.mode == Fix::Mode::fix_2d)
        mode = "2d";
    else if (fix.mode == Fix::Mode::fix_3d)
        mode = "3d";

    fmt::print("utc={} mode={} lat={} lon={} alt={} speed={} course={} hdop={} sats={}/{}\n",
               fix.utc.has_value() ? fix.utc->sec_str("%FT%TZ") : std::string("-"),
               mode,
               format_value(fix.latitude, 6),
               format_value(fix.longitude, 6),
               format_value(fix.altitude, 1),
               format_value(fix.speed, 2),
               format_value(fix.course, 1),
               format_value(fix.hdop, 2),
               format_count(fix.satellites_used),
               format_count(fix.satellites_in_view));
    // a piped output shows each fix as it comes
    std::fflush(stdout);
}

int print_fixes(int nmea_fd)
{
    // one byte per read: a live pipe must not wait for a full buffer
    sihd::sys::LineReader reader({.read_buffsize = 1, .max_line_buffsize = 512});
    if (auto opened = reader.open_fd(nmea_fd); !opened)
    {
        fmt::print(stderr, "{}\n", opened.error().message);
        return EXIT_FAILURE;
    }

    fmt::print("waiting for the GNSS receiver\n");

    NmeaTracker tracker;
    while (true)
    {
        const Result<bool> read = reader.read_next();
        if (!read && read.error().code == ErrorCode::overflow)
            continue;
        if (!read)
        {
            fmt::print(stderr, "{}\n", read.error().message);
            return EXIT_FAILURE;
        }
        if (!*read)
            break;

        ArrCharView line;
        reader.get_read_data(line);
        // a refused sentence does not stop a live receiver
        const Result<bool> closed = tracker.feed({line.data(), line.size()});
        if (closed && *closed)
            print_fix(tracker.fix());
    }

    fmt::print("no more data\n");
    return EXIT_SUCCESS;
}

} // namespace

int main(int argc, char **argv)
{
    sihd::sys::App app({
        .name = "nmea_android",
        .description = "Print the fixes of the NMEA sentences of an android LocationManager",
    });

    int nmea_fd = -1;
    app.root().bind("nmea-fd", nmea_fd, "read end of the pipe carrying the NMEA sentences");
    app.root().on_run([&] {
        if (nmea_fd < 0)
        {
            fmt::print(stderr, "--nmea-fd is required\n");
            app.exit(EXIT_FAILURE);
        }
        app.exit(print_fixes(nmea_fd));
    });

    return app.run(argc, argv);
}
