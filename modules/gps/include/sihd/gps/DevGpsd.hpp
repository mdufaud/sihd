#ifndef __SIHD_GPS_DEVGPSD_HPP__
#define __SIHD_GPS_DEVGPSD_HPP__

#include <string>
#include <string_view>

#include <sihd/net/DevTcpClient.hpp>

namespace sihd::gps
{

// gpsd client: `rx` carries the NMEA stream of gpsd, to be linked to a DevNmea
class DevGpsd: public sihd::net::DevTcpClient
{
    public:
        DevGpsd(const std::string & name, sihd::util::Node *parent = nullptr);
        virtual ~DevGpsd();

        // receiver to watch, as gpsd names it; every receiver when empty. Throws std::logic_error while running
        bool set_device(std::string_view path);

    protected:
        using sihd::net::DevTcpClient::handle;

        void handle(sihd::core::Channel *c) override;

        bool on_start() override;
        bool on_reset() override;

    private:
        void _send_watch();

        std::string _device;

        sihd::core::Channel *_channel_command;
        sihd::core::Channel *_channel_link_state;
};

} // namespace sihd::gps

#endif
