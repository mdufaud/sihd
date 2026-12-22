#include <sihd/net/DevTcpClient.hpp>
#include <sihd/util/Array.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/time.hpp>

using namespace sihd::util;

namespace sihd::net
{

SIHD_REGISTER_FACTORY(DevTcpClient)

SIHD_LOGGER;

DevTcpClient::DevTcpClient(const std::string & name, Node *parent):
    sihd::core::Device(name, parent),
    _tcp_client("tcp-client"),
    _start_sync(2),
    _stop_requested(false),
    _start_ok(false),
    _port(0),
    _buffer_capacity(4096),
    _connect_timeout(Socket::blocking_timeout),
    _reconnect_interval(1000),
    _channel_rx(nullptr),
    _channel_tx(nullptr),
    _channel_connected(nullptr)
{
    // windows shutdown does not wake a blocking recv (linux does): bound the
    // rx drain or the stop join parks forever on a quiet socket
    if constexpr (build::is_windows)
    {
        if (_tcp_client.set_recv_timeout(100) == false)
            SIHD_LOG(error, "DevTcpClient: could not set the windows recv drain timeout");
    }
    _worker.set_runnable(this);
    this->add_conf("host", &DevTcpClient::set_host);
    this->add_conf("port", &DevTcpClient::set_port);
    this->add_conf("unix_path", &DevTcpClient::set_unix_path);
    this->add_conf("buffer_capacity", &DevTcpClient::set_buffer_capacity);
    this->add_conf("poll_timeout", &DevTcpClient::set_poll_timeout);
    this->add_conf("connect_timeout", &DevTcpClient::set_connect_timeout);
    this->add_conf("reconnect_interval", &DevTcpClient::set_reconnect_interval);
}

DevTcpClient::~DevTcpClient()
{
    if (this->is_running())
        this->stop();
}

bool DevTcpClient::is_running() const
{
    return _worker.is_worker_running();
}

bool DevTcpClient::set_host(std::string_view host)
{
    _host = host;
    return true;
}

bool DevTcpClient::set_port(int port)
{
    _port = port;
    return true;
}

bool DevTcpClient::set_unix_path(std::string_view path)
{
    _unix_path = path;
    return true;
}

bool DevTcpClient::set_buffer_capacity(size_t capacity)
{
    _buffer_capacity = capacity;
    return true;
}

bool DevTcpClient::set_poll_timeout(int milliseconds)
{
    return _tcp_client.set_poll_timeout(milliseconds);
}

bool DevTcpClient::set_connect_timeout(int milliseconds)
{
    _connect_timeout = milliseconds;
    return true;
}

bool DevTcpClient::set_reconnect_interval(int milliseconds)
{
    _reconnect_interval = milliseconds;
    return true;
}

bool DevTcpClient::on_init()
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

bool DevTcpClient::on_start()
{
    auto rx = this->get_channel("rx");
    auto tx = this->get_channel("tx");
    auto connected_channel = this->get_channel("connected");
    if (SIHD_UNEXPECTED_LOG(rx) || SIHD_UNEXPECTED_LOG(tx) || SIHD_UNEXPECTED_LOG(connected_channel))
        return false;
    _channel_rx = *rx;
    _channel_tx = *tx;
    _channel_connected = *connected_channel;

    if (_unix_path.empty() && (_host.empty() || _port <= 0))
    {
        SIHD_LOG(error, "DevTcpClient: host+port or unix_path must be set");
        return false;
    }

    this->observe_channel(_channel_tx);

    _stop_requested = false;
    _start_ok = false;

    if (!_worker.start_worker("DevTcpClient"))
        return false;

    _start_sync.sync();
    if (!_start_ok)
    {
        // the worker ended on its failure: a next start must find it stopped
        _worker.stop_worker();
        (void)_tcp_client.close();
    }
    return _start_ok;
}

bool DevTcpClient::on_stop()
{
    _stop_requested = true;
    _waitable.notify_all();
    // best-effort unblock of a stuck tx send: the join below waits for it
    SIHD_UNEXPECTED_LOG(_tcp_client.socket().shutdown());
    _worker.stop_worker();
    _tcp_client.remove_observer(this);
    (void)_tcp_client.close();

    this->_set_connected(false);

    return true;
}

bool DevTcpClient::on_reset()
{
    _channel_rx = nullptr;
    _channel_tx = nullptr;
    _channel_connected = nullptr;
    return true;
}

Result<void> DevTcpClient::_connect()
{
    if (!_unix_path.empty())
        return _tcp_client.open_unix_and_connect(_unix_path);
    return _tcp_client.open_and_connect(_host, _port, _connect_timeout);
}

void DevTcpClient::_set_connected(bool connected)
{
    if (_channel_connected != nullptr)
        _channel_connected->write<bool>(0, connected);
}

bool DevTcpClient::run()
{
    auto connected = this->_connect();
    if (connected)
    {
        this->_set_connected(true);
        _tcp_client.add_observer(this);
    }
    else
        SIHD_UNEXPECTED_LOG(connected);

    _start_ok = connected.has_value();
    _start_sync.sync();

    if (!connected)
        return false;

    while (!_stop_requested)
    {
        while (!_stop_requested && _tcp_client.connected())
        {
            if (_tcp_client.socket().tls_pending())
                this->handle(&_tcp_client);
            else
                _tcp_client.poll();
        }
        if (_stop_requested)
            break;

        _tcp_client.remove_observer(this);
        this->_set_connected(false);
        (void)_tcp_client.close();

        SIHD_LOG(info, "DevTcpClient: disconnected, reconnecting...");

        while (!_stop_requested)
        {
            _waitable.wait_for(std::chrono::milliseconds(_reconnect_interval),
                               [this] { return this->_stop_requested.load(); });
            if (_stop_requested)
                break;

            auto reconnected = this->_connect();
            if (reconnected)
            {
                SIHD_LOG(info, "DevTcpClient: reconnected");
                this->_set_connected(true);
                _tcp_client.add_observer(this);
                break;
            }
            SIHD_UNEXPECTED_LOG(reconnected);
            // a failed connect leaves the socket open: the next attempt would fail on open
            (void)_tcp_client.close();
        }
    }

    return true;
}

void DevTcpClient::handle(sihd::core::Channel *c)
{
    if (c != _channel_tx)
        return;
    if (_tcp_client.connected())
        SIHD_UNEXPECTED_LOG(_tcp_client.send_all(ArrCharView(*c->array())));
    else
        SIHD_LOG(warning, "DevTcpClient: dropping tx data, client is not connected");
}

void DevTcpClient::handle(INetReceiver *receiver)
{
    if (!_tcp_client.connected())
    {
        this->_set_connected(false);
        return;
    }

    ArrByte buf(_buffer_capacity);
    // notifications must drain: the peer FIN notification is the last one
    while (true)
    {
        auto received = receiver->receive(buf);
        if (SIHD_UNEXPECTED_LOG(received) || received.value() <= 0)
            break;
        _channel_rx->write(buf);
    }
    if (!_tcp_client.connected())
        this->_set_connected(false);
}

} // namespace sihd::net
