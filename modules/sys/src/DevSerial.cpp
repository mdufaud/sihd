#include <stdexcept>

#include <sihd/sys/DevSerial.hpp>
#include <sihd/util/Array.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/time.hpp>

using namespace sihd::util;

namespace sihd::sys
{

SIHD_REGISTER_FACTORY(DevSerial)

SIHD_LOGGER;

DevSerial::DevSerial(const std::string & name, Node *parent):
    sihd::core::Device(name, parent),
    _stop_requested(false),
    _channel_rx(nullptr),
    _channel_tx(nullptr),
    _channel_connected(nullptr)
{
    this->set_poll_timeout(100);
    this->set_write_timeout(1000);
    this->set_buffer_capacity(4096);
    _worker.set_runnable(this);
    this->add_conf("device", &DevSerial::set_device);
    this->add_conf("baud_rate", &DevSerial::set_baud_rate);
    this->add_conf("data_bits", &DevSerial::set_data_bits);
    this->add_conf("parity", &DevSerial::set_parity);
    this->add_conf("stop_bits", &DevSerial::set_stop_bits);
    this->add_conf("flow_control", &DevSerial::set_flow_control);
    this->add_conf("poll_timeout", &DevSerial::set_poll_timeout);
    this->add_conf("write_timeout", &DevSerial::set_write_timeout);
    this->add_conf("buffer_capacity", &DevSerial::set_buffer_capacity);
}

DevSerial::~DevSerial()
{
    // not is_running(): the worker of an unplugged port has ended, the device is still started
    if (this->device_state() == ServiceController::Running)
        this->stop();
}

bool DevSerial::is_running() const
{
    return _worker.is_worker_running();
}

bool DevSerial::set_device(std::string_view path)
{
    if (this->is_running())
        throw std::logic_error("DevSerial: cannot change the device while running");
    if (path.empty())
    {
        SIHD_LOG(error, "DevSerial: the device path is empty");
        return false;
    }
    _device = path;
    return true;
}

bool DevSerial::set_baud_rate(int baud_rate)
{
    if (this->is_running())
        throw std::logic_error("DevSerial: cannot change the baud rate while running");
    if (baud_rate <= 0)
    {
        SIHD_LOG(error, "DevSerial: the baud rate must be positive, got {}", baud_rate);
        return false;
    }
    _settings.baud_rate = static_cast<uint32_t>(baud_rate);
    return true;
}

bool DevSerial::set_data_bits(int data_bits)
{
    if (this->is_running())
        throw std::logic_error("DevSerial: cannot change the data bits while running");
    if (data_bits < 5 || data_bits > 8)
    {
        SIHD_LOG(error, "DevSerial: data bits go from 5 to 8, got {}", data_bits);
        return false;
    }
    _settings.data_bits = static_cast<uint8_t>(data_bits);
    return true;
}

bool DevSerial::set_parity(std::string_view parity)
{
    if (this->is_running())
        throw std::logic_error("DevSerial: cannot change the parity while running");
    if (parity == "none")
        _settings.parity = SerialPort::Parity::none;
    else if (parity == "odd")
        _settings.parity = SerialPort::Parity::odd;
    else if (parity == "even")
        _settings.parity = SerialPort::Parity::even;
    else
    {
        SIHD_LOG(error, "DevSerial: unknown parity '{}'", parity);
        return false;
    }
    return true;
}

bool DevSerial::set_stop_bits(std::string_view stop_bits)
{
    if (this->is_running())
        throw std::logic_error("DevSerial: cannot change the stop bits while running");
    if (stop_bits == "one")
        _settings.stop_bits = SerialPort::StopBits::one;
    else if (stop_bits == "two")
        _settings.stop_bits = SerialPort::StopBits::two;
    else
    {
        SIHD_LOG(error, "DevSerial: unknown stop bits '{}'", stop_bits);
        return false;
    }
    return true;
}

bool DevSerial::set_flow_control(std::string_view flow_control)
{
    if (this->is_running())
        throw std::logic_error("DevSerial: cannot change the flow control while running");
    if (flow_control == "none")
        _settings.flow_control = SerialPort::FlowControl::none;
    else if (flow_control == "hardware")
        _settings.flow_control = SerialPort::FlowControl::hardware;
    else if (flow_control == "software")
        _settings.flow_control = SerialPort::FlowControl::software;
    else
    {
        SIHD_LOG(error, "DevSerial: unknown flow control '{}'", flow_control);
        return false;
    }
    return true;
}

bool DevSerial::set_poll_timeout(int milliseconds)
{
    if (this->is_running())
        throw std::logic_error("DevSerial: cannot change the poll timeout while running");
    if (milliseconds <= 0)
    {
        SIHD_LOG(error, "DevSerial: the poll timeout must be positive, got {}", milliseconds);
        return false;
    }
    _poll_timeout = milliseconds;
    return true;
}

bool DevSerial::set_write_timeout(int milliseconds)
{
    if (milliseconds <= 0)
    {
        SIHD_LOG(error, "DevSerial: the write timeout must be positive, got {}", milliseconds);
        return false;
    }
    _write_timeout = milliseconds;
    return true;
}

bool DevSerial::set_buffer_capacity(int bytes)
{
    if (this->is_running())
        throw std::logic_error("DevSerial: cannot change the buffer capacity while running");
    if (bytes <= 0)
    {
        SIHD_LOG(error, "DevSerial: the buffer capacity must be positive, got {}", bytes);
        return false;
    }
    _buffer_capacity = static_cast<size_t>(bytes);
    return true;
}

bool DevSerial::on_init()
{
    sihd::core::Channel *rx = this->add_unlinked_channel_resizable("rx", Type::TYPE_BYTE, 1, _buffer_capacity);
    sihd::core::Channel *tx = this->add_unlinked_channel_resizable("tx", Type::TYPE_BYTE, 1, _buffer_capacity);
    // the same payload twice is two messages
    for (sihd::core::Channel *channel : {rx, tx})
    {
        if (channel != nullptr)
            channel->set_write_on_change(false);
    }
    this->add_unlinked_channel("connected", Type::TYPE_BOOL, 1);
    return true;
}

bool DevSerial::on_start()
{
    auto rx = this->get_channel("rx");
    auto tx = this->get_channel("tx");
    auto connected = this->get_channel("connected");
    if (SIHD_UNEXPECTED_LOG(rx) || SIHD_UNEXPECTED_LOG(tx) || SIHD_UNEXPECTED_LOG(connected))
        return false;
    _channel_rx = *rx;
    _channel_tx = *tx;
    _channel_connected = *connected;

    if (_device.empty())
    {
        SIHD_LOG(error, "DevSerial: device must be set");
        return false;
    }
    auto opened = _port.open(_device, _settings);
    if (SIHD_UNEXPECTED_LOG(opened))
        return false;

    this->observe_channel(_channel_tx);
    // before the worker: its disconnection must be the last value
    this->_set_connected(true);

    _stop_requested = false;
    if (!_worker.start_sync_worker("DevSerial"))
    {
        this->remove_channels_observation();
        _port.close();
        this->_set_connected(false);
        return false;
    }
    return true;
}

bool DevSerial::on_stop()
{
    _stop_requested = true;
    _worker.stop_worker();
    _port.close();
    this->_set_connected(false);
    return true;
}

bool DevSerial::on_reset()
{
    _channel_rx = nullptr;
    _channel_tx = nullptr;
    _channel_connected = nullptr;
    return true;
}

void DevSerial::_set_connected(bool connected)
{
    if (_channel_connected != nullptr)
        _channel_connected->write<bool>(0, connected);
}

bool DevSerial::run()
{
    ArrByte buffer;
    // what rx takes in one write: it keeps the capacity of init, and a linked one only had to match that
    buffer.resize(_channel_rx->resizable() ? _channel_rx->byte_capacity() : _channel_rx->byte_size());
    const Duration poll_timeout(time::milli(_poll_timeout));

    while (!_stop_requested)
    {
        auto received = _port.read(buffer.buf(), buffer.size(), poll_timeout);
        if (received)
        {
            if (!_channel_rx->write(ArrByteView(buffer.buf(), *received)))
                SIHD_LOG(error, "DevSerial: dropping {} rx bytes, channel write failed", *received);
        }
        else if (received.error().code != ErrorCode::timeout)
        {
            SIHD_UNEXPECTED_LOG(received);
            // no close here: a tx write may be using the port, on_stop closes it
            this->_set_connected(false);
            return false;
        }
    }
    return true;
}

void DevSerial::handle(sihd::core::Channel *c)
{
    if (c != _channel_tx)
        return;
    const ArrByteView data(*c->array());
    auto written = _port.write(data, Duration(time::milli(_write_timeout.load())));
    if (SIHD_UNEXPECTED_LOG(written))
        return;
    if (*written < data.size())
        SIHD_LOG(error, "DevSerial: tx timeout, {} bytes written out of {}", *written, data.size());
}

} // namespace sihd::sys
