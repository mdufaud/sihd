#ifndef __SIHD_GPS_FIXPORTS_HPP__
#define __SIHD_GPS_FIXPORTS_HPP__

#include <sihd/core/Device.hpp>
#include <sihd/gps/Fix.hpp>

namespace sihd::gps
{

class FixPorts
{
    public:
        bool declare(sihd::core::Device & device);
        void write(const Fix & fix);

    private:
        sihd::core::Channel *_channel_position = nullptr;
        sihd::core::Channel *_channel_motion = nullptr;
        sihd::core::Channel *_channel_dop = nullptr;
        sihd::core::Channel *_channel_mode = nullptr;
        sihd::core::Channel *_channel_satellites = nullptr;
        sihd::core::Channel *_channel_utc = nullptr;
};

} // namespace sihd::gps

#endif
