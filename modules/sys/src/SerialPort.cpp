#include <sihd/sys/SerialPort.hpp>

using namespace sihd::util;
using enum sihd::util::ErrorCode;

namespace sihd::sys
{

namespace
{

Result<void> check_settings(const SerialPort::Settings & settings)
{
    if (settings.baud_rate == 0)
        return std::unexpected(Error(invalid_argument, "the serial baud rate must be positive"));
    if (settings.data_bits < 5 || settings.data_bits > 8)
        return std::unexpected(Error(invalid_argument, "serial data bits go from 5 to 8, got {}", settings.data_bits));
    // linux would send 1.5 stop bits, windows refuses the pair
    if (settings.data_bits == 5 && settings.stop_bits == SerialPort::StopBits::two)
        return std::unexpected(Error(invalid_argument, "5 serial data bits cannot have 2 stop bits"));
    return {};
}

} // namespace

Result<void> SerialPort::open(const std::string & path, const Settings & settings)
{
    if (this->is_open())
        return std::unexpected(Error(already_exists, "the serial port is already open"));
    auto checked = check_settings(settings);
    SIHD_UNEXPECTED_RETURN(checked);
    return this->_open(path, settings);
}

bool SerialPort::is_open() const
{
    return _impl != nullptr;
}

Result<void> SerialPort::_check_open() const
{
    if (_impl == nullptr)
        return std::unexpected(Error(not_initialized, "the serial port is not open"));
    return {};
}

} // namespace sihd::sys
