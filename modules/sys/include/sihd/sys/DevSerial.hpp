#ifndef __SIHD_SYS_DEVSERIAL_HPP__
#define __SIHD_SYS_DEVSERIAL_HPP__

#include <atomic>
#include <string>

#include <sihd/core/Device.hpp>
#include <sihd/sys/SerialPort.hpp>
#include <sihd/util/IRunnable.hpp>
#include <sihd/util/Worker.hpp>

namespace sihd::sys
{

class DevSerial: public sihd::core::Device,
                 protected sihd::util::IRunnable
{
    public:
        DevSerial(const std::string & name, sihd::util::Node *parent = nullptr);
        virtual ~DevSerial();

        bool is_running() const override;

        // setters throw std::logic_error while running, set_write_timeout aside: it applies at once
        bool set_device(std::string_view path);
        bool set_baud_rate(int baud_rate);
        bool set_data_bits(int data_bits);
        // "none", "odd" or "even"
        bool set_parity(std::string_view parity);
        // "one" or "two"
        bool set_stop_bits(std::string_view stop_bits);
        // "none", "hardware" or "software"
        bool set_flow_control(std::string_view flow_control);
        bool set_poll_timeout(int milliseconds);
        bool set_write_timeout(int milliseconds);
        bool set_buffer_capacity(int bytes);

    protected:
        using sihd::core::Device::handle;

        void handle(sihd::core::Channel *c) override;

        bool on_init() override;
        bool on_start() override;
        bool on_stop() override;
        bool on_reset() override;

        bool run() override;

    private:
        void _set_connected(bool connected);

        SerialPort _port;
        sihd::util::Worker _worker;
        std::atomic<bool> _stop_requested;

        std::string _device;
        SerialPort::Settings _settings;
        int _poll_timeout;
        // read by the tx handler while the device runs
        std::atomic<int> _write_timeout;
        size_t _buffer_capacity;

        sihd::core::Channel *_channel_rx;
        sihd::core::Channel *_channel_tx;
        sihd::core::Channel *_channel_connected;
};

} // namespace sihd::sys

#endif
