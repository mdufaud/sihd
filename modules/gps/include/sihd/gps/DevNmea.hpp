#ifndef __SIHD_GPS_DEVNMEA_HPP__
#define __SIHD_GPS_DEVNMEA_HPP__

#include <memory>
#include <string>
#include <string_view>

#include <sihd/core/Device.hpp>
#include <sihd/gps/NmeaTracker.hpp>

namespace sihd::gps
{

class FixPorts;

class DevNmea: public sihd::core::Device
{
    public:
        DevNmea(const std::string & name, sihd::util::Node *parent = nullptr);
        virtual ~DevNmea();

        bool is_running() const override;

        bool set_buffer_capacity(int bytes);

    protected:
        using sihd::core::Device::handle;

        void handle(sihd::core::Channel *c) override;

        bool on_init() override;
        bool on_start() override;
        bool on_stop() override;
        bool on_reset() override;

    private:
        void _consume(std::string_view chunk);
        void _decode_line();

        std::unique_ptr<FixPorts> _ports;
        NmeaTracker _tracker;
        std::string _line;
        // inside an overlong line, until its end
        bool _dropping_line;
        size_t _buffer_capacity;

        sihd::core::Channel *_channel_rx;
};

} // namespace sihd::gps

#endif
