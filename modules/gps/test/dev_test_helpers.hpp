#ifndef __SIHD_GPS_DEV_TEST_HELPERS_HPP__
#define __SIHD_GPS_DEV_TEST_HELPERS_HPP__

#include <cstdint>
#include <limits>
#include <string>

#include <fmt/format.h>

#include <sihd/core/Device.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/Timestamp.hpp>
#include <sihd/util/build.hpp>

namespace test
{

inline constexpr double unknown = std::numeric_limits<double>::quiet_NaN();

// wine has no Geolocator: its activation answers E_NOTIMPL at once
inline bool may_have_location_service()
{
    return sihd::util::build::is_windows && !sihd::sys::os::is_run_by_wine();
}

// every output port as one text: NaN compares and a mismatch shows the whole fix
struct Ports
{
        double latitude = unknown;
        double longitude = unknown;
        double altitude = unknown;
        double speed = unknown;
        double course = unknown;
        double pdop = unknown;
        double hdop = unknown;
        double vdop = unknown;
        int32_t mode = 0;
        int32_t used = -1;
        int32_t in_view = -1;
        int64_t utc = 0;

        std::string text() const
        {
            return fmt::format("position={},{},{} motion={},{} dop={},{},{} mode={} satellites={},{} utc={}",
                               latitude,
                               longitude,
                               altitude,
                               speed,
                               course,
                               pdop,
                               hdop,
                               vdop,
                               mode,
                               used,
                               in_view,
                               utc);
        }
};

inline std::string read_ports(sihd::core::Device & device)
{
    const auto channel = [&device](const std::string & name) {
        return device.get_channel(name).value();
    };
    const Ports ports = {
        .latitude = channel("position")->read<double>(0),
        .longitude = channel("position")->read<double>(1),
        .altitude = channel("position")->read<double>(2),
        .speed = channel("motion")->read<double>(0),
        .course = channel("motion")->read<double>(1),
        .pdop = channel("dop")->read<double>(0),
        .hdop = channel("dop")->read<double>(1),
        .vdop = channel("dop")->read<double>(2),
        .mode = channel("mode")->read<int32_t>(0),
        .used = channel("satellites")->read<int32_t>(0),
        .in_view = channel("satellites")->read<int32_t>(1),
        .utc = channel("utc")->read<int64_t>(0),
    };
    return ports.text();
}

} // namespace test

#endif
