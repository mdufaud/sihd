#ifndef __SIHD_SYS_SERIALPORT_HPP__
#define __SIHD_SYS_SERIALPORT_HPP__

#include <cstdint>
#include <memory>
#include <string>

#include <sihd/util/ArrayView.hpp>
#include <sihd/util/Duration.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/build.hpp>

namespace sihd::sys
{

// one thread may read while another writes
class SerialPort
{
    public:
        static constexpr bool supported = sihd::util::build::is_windows
                                          || (sihd::util::build::is_linux && !sihd::util::build::is_emscripten);

        enum class Parity
        {
            none,
            odd,
            even,
        };

        enum class StopBits
        {
            one,
            two,
        };

        enum class FlowControl
        {
            none,
            // the RTS and CTS lines
            hardware,
            // the XON (0x11) and XOFF (0x13) bytes, which the stream cannot carry anymore
            software,
        };

        struct Settings
        {
                uint32_t baud_rate = 115200;
                // 5 to 8
                uint8_t data_bits = 8;
                Parity parity = Parity::none;
                StopBits stop_bits = StopBits::one;
                FlowControl flow_control = FlowControl::none;
        };

        SerialPort();
        ~SerialPort();

        SerialPort(SerialPort && other) noexcept;
        SerialPort & operator=(SerialPort && other) noexcept;

        SerialPort(const SerialPort &) = delete;
        SerialPort & operator=(const SerialPort &) = delete;

        // /dev/ttyUSB0 or COM3, would_block while another program holds the port
        sihd::util::Result<void> open(const std::string & path, const Settings & settings);
        void close();
        bool is_open() const;

        // a negative timeout waits forever, zero does not wait, closed once the port was unplugged
        sihd::util::Result<size_t> read(void *data, size_t size, sihd::util::Duration timeout);
        // a timeout after a partial write returns its size
        sihd::util::Result<size_t> write(sihd::util::ArrByteView data, sihd::util::Duration timeout);

        // waits until the written bytes left, as long as the flow control holds them
        sihd::util::Result<void> drain();
        // drops the bytes received but not read, and those written but not sent
        sihd::util::Result<void> discard();

        // not_supported on windows
        sihd::util::Result<int> pollable_fd() const;

    private:
        struct Impl;

        sihd::util::Result<void> _open(const std::string & path, const Settings & settings);
        sihd::util::Result<void> _check_open() const;

        std::unique_ptr<Impl> _impl;
};

} // namespace sihd::sys

#endif
