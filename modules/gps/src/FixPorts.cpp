#include "FixPorts.hpp"

#include <array>
#include <cstdint>
#include <limits>

#include <sihd/util/Array.hpp>

using namespace sihd::util;

namespace sihd::gps
{

namespace
{

double or_nan(const std::optional<double> & value)
{
    return value.value_or(std::numeric_limits<double>::quiet_NaN());
}

int32_t or_unknown(const std::optional<uint32_t> & count)
{
    return count.has_value() ? static_cast<int32_t>(*count) : -1;
}

int32_t mode_value(Fix::Mode mode)
{
    switch (mode)
    {
        case Fix::Mode::fix_2d:
            return 2;
        case Fix::Mode::fix_3d:
            return 3;
        case Fix::Mode::none:
            break;
    }
    return 0;
}

bool add_port(sihd::core::Device & device,
              const std::string & name,
              Type type,
              size_t size,
              sihd::core::Channel *& port)
{
    port = device.add_channel(name, type, size);
    if (port == nullptr)
        return false;
    // a receiver standing still must keep notifying
    port->set_write_on_change(false);
    return true;
}

} // namespace

bool FixPorts::declare(sihd::core::Device & device)
{
    return add_port(device, "position", Type::TYPE_DOUBLE, 3, _channel_position)
           && add_port(device, "motion", Type::TYPE_DOUBLE, 2, _channel_motion)
           && add_port(device, "dop", Type::TYPE_DOUBLE, 3, _channel_dop)
           && add_port(device, "mode", Type::TYPE_INT, 1, _channel_mode)
           && add_port(device, "satellites", Type::TYPE_INT, 2, _channel_satellites)
           && add_port(device, "utc", Type::TYPE_LONG, 1, _channel_utc);
}

void FixPorts::write(const Fix & fix)
{
    const std::array<double, 3> position = {or_nan(fix.latitude), or_nan(fix.longitude), or_nan(fix.altitude)};
    const std::array<double, 2> motion = {or_nan(fix.speed), or_nan(fix.course)};
    const std::array<double, 3> dop = {or_nan(fix.pdop), or_nan(fix.hdop), or_nan(fix.vdop)};
    const std::array<int32_t, 2> satellites = {or_unknown(fix.satellites_used), or_unknown(fix.satellites_in_view)};
    const int64_t utc = fix.utc.has_value() ? fix.utc->nanoseconds() : 0;

    _channel_position->write(ArrByteView(position));
    _channel_motion->write(ArrByteView(motion));
    _channel_dop->write(ArrByteView(dop));
    _channel_mode->write<int32_t>(0, mode_value(fix.mode));
    _channel_satellites->write(ArrByteView(satellites));
    // last: the tick of the consumers, the other ports are up to date when it notifies
    _channel_utc->write<int64_t>(0, utc);
}

} // namespace sihd::gps
