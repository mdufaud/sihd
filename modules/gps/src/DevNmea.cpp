#include <sihd/gps/DevNmea.hpp>
#include <sihd/util/Array.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/Result.hpp>

#include "FixPorts.hpp"

using namespace sihd::util;

namespace sihd::gps
{

SIHD_REGISTER_FACTORY(DevNmea)

SIHD_NEW_LOGGER("sihd::gps");

namespace
{

// an NMEA sentence is 82 bytes at most, some receivers go further
constexpr size_t max_line_size = 512;

} // namespace

DevNmea::DevNmea(const std::string & name, Node *parent):
    sihd::core::Device(name, parent),
    _ports(std::make_unique<FixPorts>()),
    _dropping_line(false),
    _channel_rx(nullptr)
{
    this->set_buffer_capacity(4096);
    this->add_conf("buffer_capacity", &DevNmea::set_buffer_capacity);
}

DevNmea::~DevNmea()
{
    // the observed channel may belong to another device and outlive this one
    if (this->is_running())
        this->stop();
}

bool DevNmea::is_running() const
{
    return this->device_state() == ServiceController::Running;
}

bool DevNmea::set_buffer_capacity(int bytes)
{
    if (bytes <= 0)
    {
        SIHD_LOG(error, "DevNmea: the buffer capacity must be positive, got {}", bytes);
        return false;
    }
    _buffer_capacity = static_cast<size_t>(bytes);
    return true;
}

bool DevNmea::on_init()
{
    sihd::core::Channel *rx = this->add_unlinked_channel_resizable("rx", Type::TYPE_BYTE, 1, _buffer_capacity);
    // the same chunk twice is two chunks
    if (rx != nullptr)
        rx->set_write_on_change(false);
    return _ports->declare(*this);
}

bool DevNmea::on_start()
{
    auto rx = this->get_channel("rx");
    if (SIHD_UNEXPECTED_LOG(rx))
        return false;
    _channel_rx = *rx;

    _line.clear();
    _dropping_line = false;
    _tracker.reset();

    this->observe_channel(_channel_rx);
    return true;
}

bool DevNmea::on_stop()
{
    this->remove_channels_observation();
    return true;
}

bool DevNmea::on_reset()
{
    _channel_rx = nullptr;
    return true;
}

void DevNmea::handle(sihd::core::Channel *c)
{
    if (c != _channel_rx)
        return;
    this->_consume(ArrCharView(*c->array()));
}

void DevNmea::_consume(std::string_view chunk)
{
    while (!chunk.empty())
    {
        const size_t end = chunk.find('\n');
        const std::string_view piece = chunk.substr(0, end);
        if (!_dropping_line && _line.size() + piece.size() <= max_line_size)
            _line += piece;
        else
            _dropping_line = true;

        if (end == std::string_view::npos)
            break;
        if (!_dropping_line)
            this->_decode_line();
        _line.clear();
        _dropping_line = false;
        chunk.remove_prefix(end + 1);
    }
}

void DevNmea::_decode_line()
{
    if (_line.ends_with('\r'))
        _line.pop_back();
    // gpsd JSON and AIS share the stream
    if (!_line.starts_with('$'))
        return;
    const Result<bool> closed = _tracker.feed(_line);
    if (!closed)
        SIHD_LOG(debug, "DevNmea: skipping a sentence: {}", closed.error().message);
    else if (*closed)
        _ports->write(_tracker.fix());
}

} // namespace sihd::gps
