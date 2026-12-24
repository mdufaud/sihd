#include <algorithm>
#include <stdexcept>

#include <fmt/format.h>

#include <sihd/gps/DevGpsd.hpp>
#include <sihd/util/Array.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/Result.hpp>

using namespace sihd::util;

namespace sihd::gps
{

SIHD_REGISTER_FACTORY(DevGpsd)

SIHD_LOGGER;

DevGpsd::DevGpsd(const std::string & name, Node *parent):
    sihd::net::DevTcpClient(name, parent),
    _channel_command(nullptr),
    _channel_link_state(nullptr)
{
    this->set_host("localhost");
    this->set_port(2947);
    this->add_conf("device", &DevGpsd::set_device);
}

DevGpsd::~DevGpsd()
{
    // the worker notifies this class: it must end before the members go
    if (this->device_state() == ServiceController::Running)
        this->stop();
}

bool DevGpsd::set_device(std::string_view path)
{
    if (this->is_running())
        throw std::logic_error("DevGpsd: cannot change the device while running");
    // written unescaped in a JSON string
    const bool breaks_json = std::ranges::any_of(path, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte < 0x20 || byte == 0x7f || c == '"' || c == '\\';
    });
    if (breaks_json)
    {
        SIHD_LOG(error, "DevGpsd: the device path cannot hold a quote, a backslash or a control character");
        return false;
    }
    _device = path;
    return true;
}

bool DevGpsd::on_start()
{
    auto tx = this->get_channel("tx");
    auto connected = this->get_channel("connected");
    if (SIHD_UNEXPECTED_LOG(tx) || SIHD_UNEXPECTED_LOG(connected))
        return false;
    _channel_command = *tx;
    _channel_link_state = *connected;

    // before the client starts: its worker writes the first connection
    this->observe_channel(_channel_link_state);
    return sihd::net::DevTcpClient::on_start();
}

bool DevGpsd::on_reset()
{
    _channel_command = nullptr;
    _channel_link_state = nullptr;
    return sihd::net::DevTcpClient::on_reset();
}

void DevGpsd::handle(sihd::core::Channel *c)
{
    if (c != _channel_link_state)
        sihd::net::DevTcpClient::handle(c);
    else if (c->read<bool>(0))
        this->_send_watch();
}

void DevGpsd::_send_watch()
{
    const std::string device = _device.empty() ? "" : fmt::format(R"(,"device":"{}")", _device);
    const std::string watch = fmt::format("?WATCH={{\"enable\":true,\"nmea\":true{}}}\n", device);
    if (!_channel_command->write(ArrByteView(watch)))
        SIHD_LOG(error, "DevGpsd: could not send the watch command, no data will come");
}

} // namespace sihd::gps
