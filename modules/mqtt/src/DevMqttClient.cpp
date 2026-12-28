#include <algorithm>
#include <stdexcept>

#include <fmt/format.h>

#include <sihd/mqtt/DevMqttClient.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/Stopwatch.hpp>
#include <sihd/util/time.hpp>

#include "topics.hpp"

#define CHANNEL_CONNECTED "connected"

using namespace sihd::util;
using sihd::core::Channel;

namespace sihd::mqtt
{

SIHD_REGISTER_FACTORY(DevMqttClient)

SIHD_NEW_LOGGER("sihd::mqtt");

namespace
{

// bounds how late a stop request is seen by a loop its DISCONNECT did not wake
constexpr Duration loop_slice(time::milli(100));
constexpr Duration disconnect_bound(time::sec(1));

} // namespace

DevMqttClient::DevMqttClient(const std::string & name, Node *parent):
    sihd::core::Device(name, parent),
    _start_sync(2),
    _stop_requested(false),
    _start_ok(false),
    _accepted(false),
    _refused(false),
    _unanswered(0),
    _port(0),
    _protocol(Protocol::v311),
    _session_expiry(0),
    _keepalive(0),
    _qos(0),
    _buffer_capacity(0),
    _connect_timeout(0),
    _reconnect_interval(0),
    _channel_connected(nullptr)
{
    _worker.set_runnable(this);
    this->set_port(1883);
    this->set_keepalive(60000);
    this->set_qos(0);
    this->set_buffer_capacity(4096);
    this->set_connect_timeout(5000);
    this->set_reconnect_interval(1000);

    this->add_conf("host", &DevMqttClient::set_host);
    this->add_conf("port", &DevMqttClient::set_port);
    this->add_conf("client_id", &DevMqttClient::set_client_id);
    this->add_conf("username", &DevMqttClient::set_username);
    this->add_conf("password", &DevMqttClient::set_password);
    this->add_conf("ca_file", &DevMqttClient::set_ca_file);
    this->add_conf("protocol", &DevMqttClient::set_protocol);
    this->add_conf("session_expiry", &DevMqttClient::set_session_expiry);
    this->add_conf("keepalive", &DevMqttClient::set_keepalive);
    this->add_conf("qos", &DevMqttClient::set_qos);
    this->add_conf("publish_prefix", &DevMqttClient::set_publish_prefix);
    this->add_conf("buffer_capacity", &DevMqttClient::set_buffer_capacity);
    this->add_conf("connect_timeout", &DevMqttClient::set_connect_timeout);
    this->add_conf("reconnect_interval", &DevMqttClient::set_reconnect_interval);
}

DevMqttClient::~DevMqttClient()
{
    if (this->is_running())
        this->stop();
}

bool DevMqttClient::is_running() const
{
    return _worker.is_worker_running();
}

void DevMqttClient::_refuse_while_running(std::string_view what) const
{
    if (this->is_running())
        throw std::logic_error(fmt::format("DevMqttClient: cannot change the {} while running", what));
}

bool DevMqttClient::set_host(const std::string & host)
{
    this->_refuse_while_running("host");
    _host = host;
    return true;
}

bool DevMqttClient::set_port(int port)
{
    this->_refuse_while_running("port");
    if (port < 1 || port > 65535)
        return false;
    _port = port;
    return true;
}

bool DevMqttClient::set_client_id(const std::string & client_id)
{
    this->_refuse_while_running("client id");
    _client_id = client_id;
    return true;
}

bool DevMqttClient::set_username(const std::string & username)
{
    this->_refuse_while_running("username");
    _username = username;
    return true;
}

bool DevMqttClient::set_password(const std::string & password)
{
    this->_refuse_while_running("password");
    _password = password;
    return true;
}

bool DevMqttClient::set_ca_file(const std::string & ca_file)
{
    this->_refuse_while_running("CA file");
    _ca_file = ca_file;
    return true;
}

bool DevMqttClient::set_protocol(const std::string & protocol)
{
    this->_refuse_while_running("protocol");
    if (protocol != "3.1.1" && protocol != "5")
        return false;
    _protocol = protocol == "5" ? Protocol::v5 : Protocol::v311;
    return true;
}

bool DevMqttClient::set_session_expiry(int milliseconds)
{
    this->_refuse_while_running("session expiry");
    if (milliseconds < 0)
        return false;
    _session_expiry = milliseconds;
    return true;
}

bool DevMqttClient::set_keepalive(int milliseconds)
{
    this->_refuse_while_running("keepalive");
    if (milliseconds < 5000 || milliseconds > 65535000)
        return false;
    _keepalive = milliseconds;
    return true;
}

bool DevMqttClient::set_qos(int qos)
{
    this->_refuse_while_running("QoS");
    if (qos < static_cast<int>(Qos::at_most_once) || qos > static_cast<int>(Qos::exactly_once))
        return false;
    _qos = qos;
    return true;
}

bool DevMqttClient::set_publish_prefix(const std::string & prefix)
{
    this->_refuse_while_running("publish prefix");
    _publish_prefix = prefix;
    return true;
}

bool DevMqttClient::set_buffer_capacity(size_t capacity)
{
    this->_refuse_while_running("buffer capacity");
    if (capacity == 0)
        return false;
    _buffer_capacity = capacity;
    return true;
}

bool DevMqttClient::set_connect_timeout(int milliseconds)
{
    this->_refuse_while_running("connect timeout");
    if (milliseconds <= 0)
        return false;
    _connect_timeout = milliseconds;
    return true;
}

bool DevMqttClient::set_reconnect_interval(int milliseconds)
{
    this->_refuse_while_running("reconnect interval");
    if (milliseconds <= 0)
        return false;
    _reconnect_interval = milliseconds;
    return true;
}

bool DevMqttClient::add_subscription(const std::string & name, const std::string & topic_filter)
{
    const ServiceController::State state = this->device_state();
    if (state != ServiceController::None && state != ServiceController::Configured)
        throw std::logic_error("DevMqttClient: cannot add a subscription once initialized");

    if (name.empty() || name == CHANNEL_CONNECTED || !topics::is_valid_filter(topic_filter))
        return false;
    const bool clashes = std::ranges::any_of(_subscriptions, [&](const Subscription & subscription) {
        return subscription.name == name || topics::filters_overlap(subscription.filter, topic_filter);
    });
    if (clashes)
        return false;
    _subscriptions.push_back({name, topic_filter});
    return true;
}

bool DevMqttClient::on_init()
{
    for (const Subscription & subscription : _subscriptions)
    {
        Channel *output = this->add_unlinked_channel_resizable(subscription.name, Type::TYPE_BYTE, 1, _buffer_capacity);
        if (output != nullptr)
            // the same payload twice is two messages
            output->set_write_on_change(false);
    }
    this->add_unlinked_channel(CHANNEL_CONNECTED, Type::TYPE_BOOL, 1);
    return true;
}

bool DevMqttClient::_bind_channels()
{
    auto connected = this->get_channel(CHANNEL_CONNECTED);
    if (SIHD_UNEXPECTED_LOG(connected))
        return false;
    _channel_connected = *connected;

    for (Subscription & subscription : _subscriptions)
    {
        auto output = this->get_channel(subscription.name);
        if (SIHD_UNEXPECTED_LOG(output))
            return false;
        subscription.channel = *output;
    }

    auto inputs = this->linked_channels();
    if (SIHD_UNEXPECTED_LOG(inputs))
        return false;
    _inputs.clear();
    for (const auto & [name, input] : *inputs)
    {
        const std::string topic = _publish_prefix.empty() ? name : fmt::format("{}/{}", _publish_prefix, name);
        _inputs.emplace(input, Publication {name, topic});
    }
    return true;
}

bool DevMqttClient::_create_client()
{
    _client.emplace(_client_id, *this);
    if (!_client->set_protocol(_protocol) || !_client->set_keepalive(Duration(time::milli(_keepalive))))
        return false;
    if (!_client->set_session_expiry(Duration(time::milli(_session_expiry))))
        return false;
    if (!_username.empty() && !_client->set_credentials(_username, _password))
        return false;
    return _ca_file.empty() || this->_configure_tls();
}

bool DevMqttClient::_configure_tls()
{
    sihd::crypto::TlsContext context;
    auto loaded = context.init(false).and_then([&] { return context.load_ca_cert(_ca_file); });
    if (SIHD_UNEXPECTED_LOG(loaded))
        return false;
    return _client->set_tls_context(context);
}

bool DevMqttClient::on_start()
{
    if (_host.empty())
    {
        SIHD_LOG(error, "DevMqttClient: {} needs a host", this->name());
        return false;
    }
    if (!this->_bind_channels())
        return false;
    if (!this->_create_client())
    {
        SIHD_LOG(error, "DevMqttClient: {} could not configure the client", this->name());
        _client.reset();
        return false;
    }

    // observed before the worker starts: a write made in reaction to 'connected' is published
    for (const auto & [input, publication] : _inputs)
        this->observe_channel(input);

    _stop_requested = false;
    _start_ok = false;

    const bool started = _worker.start_worker("DevMqttClient");
    if (started)
        _start_sync.sync();

    if (!_start_ok)
    {
        // the worker ended on its failure: a next start must find it stopped
        _worker.stop_worker();
        this->remove_channels_observation();
        _client.reset();
        this->_set_connected(false);
    }
    return _start_ok;
}

bool DevMqttClient::on_stop()
{
    {
        auto lock = _waitable.guard();
        _stop_requested = true;
    }
    _waitable.notify_all();
    // wakes the loop of the worker, or abandons its name resolution
    if (_client)
        (void)_client->disconnect();
    const bool stopped = _worker.stop_worker();
    _client.reset();

    this->_set_connected(false);

    return stopped;
}

bool DevMqttClient::on_reset()
{
    for (Subscription & subscription : _subscriptions)
        subscription.channel = nullptr;
    _inputs.clear();
    _channel_connected = nullptr;
    return true;
}

Result<void> DevMqttClient::_connect()
{
    _accepted = false;
    _refused = false;
    _unanswered = _subscriptions.size();

    const Stopwatch watch;
    auto started = _client->connect(_host, _port);
    SIHD_UNEXPECTED_RETURN(started);

    const Duration bound(time::milli(_connect_timeout));
    while (!_stop_requested && !(_accepted && _unanswered == 0))
    {
        const Duration left = bound - watch.time();
        if (left <= Duration(0))
        {
            // refuses writes until the next connect(), which keeps the unacknowledged messages
            (void)_client->disconnect();
            return std::unexpected(Error(ErrorCode::timeout,
                                         "mqtt connect: no answer from {}:{} in {} ms",
                                         _host,
                                         _port,
                                         _connect_timeout));
        }
        auto looped = _client->loop(std::min(left, loop_slice));
        SIHD_UNEXPECTED_RETURN(looped);
    }
    return {};
}

void DevMqttClient::_reconnect()
{
    SIHD_LOG(info, "DevMqttClient: disconnected, reconnecting...");

    while (!_stop_requested)
    {
        _waitable.wait_for(Duration(time::milli(_reconnect_interval)), [this] { return this->_stop_requested.load(); });
        if (_stop_requested)
            return;

        auto reconnected = this->_connect();
        if (_stop_requested)
            return;
        if (reconnected)
        {
            SIHD_LOG(info, "DevMqttClient: reconnected");
            return;
        }
        SIHD_UNEXPECTED_LOG(reconnected);
        // an attempt left unfinished calls no on_disconnect()
        this->_set_connected(false);
    }
}

void DevMqttClient::_disconnect()
{
    (void)_client->disconnect();
    const Stopwatch watch;
    // loop() fails once the connection is closed
    while (watch.time() < disconnect_bound)
    {
        if (!_client->loop(loop_slice))
            return;
    }
}

void DevMqttClient::_set_connected(bool connected)
{
    if (_channel_connected != nullptr)
        _channel_connected->write<bool>(0, connected);
}

bool DevMqttClient::run()
{
    auto connected = this->_connect();
    SIHD_UNEXPECTED_LOG(connected);

    _start_ok = connected.has_value() && !_refused;
    _start_sync.sync();

    while (_start_ok && !_stop_requested)
    {
        auto looped = _client->loop(loop_slice);
        if (looped || _stop_requested)
            continue;
        SIHD_UNEXPECTED_LOG(looped);
        this->_set_connected(false);
        this->_reconnect();
    }
    this->_disconnect();

    return _start_ok;
}

void DevMqttClient::on_connect()
{
    _accepted = true;
    for (const Subscription & subscription : _subscriptions)
    {
        auto subscribed = _client->subscribe(subscription.filter, static_cast<Qos>(_qos));
        SIHD_UNEXPECTED_LOG(subscribed);
    }
    // after the subscriptions: what is published in reaction is received back
    this->_set_connected(true);
}

void DevMqttClient::on_disconnect()
{
    this->_set_connected(false);
}

void DevMqttClient::on_subscribe([[maybe_unused]] std::string_view filter, const Result<void> & result)
{
    --_unanswered;
    if (SIHD_UNEXPECTED_LOG(result))
        _refused = true;
}

void DevMqttClient::on_message(const Message & message)
{
    // subscriptions never overlap: one match at most
    const auto it = std::ranges::find_if(_subscriptions, [&](const Subscription & subscription) {
        return topics::filters_overlap(subscription.filter, message.topic);
    });
    if (it == _subscriptions.end())
        return;

    const Channel *output = it->channel;
    // always resizable: the framework refuses to link the port to a fixed size channel
    if (message.payload.byte_size() > output->byte_capacity())
    {
        SIHD_LOG(warning,
                 "DevMqttClient: dropping {} bytes for '{}', over the channel capacity",
                 message.payload.byte_size(),
                 it->name);
        return;
    }
    if (!it->channel->write(message.payload))
        SIHD_LOG(warning, "DevMqttClient: could not write '{}'", it->name);
}

void DevMqttClient::handle(Channel *c)
{
    const ArrByteView payload(*c->array());

    const auto [first, last] = _inputs.equal_range(c);
    for (auto it = first; it != last; ++it)
    {
        const Publication & publication = it->second;
        auto published = _client->publish(publication.topic, payload, static_cast<Qos>(_qos));
        if (published)
            continue;
        if (published.error().code == ErrorCode::closed)
            SIHD_LOG(warning, "DevMqttClient: dropping '{}' data, client is not connected", publication.name);
        else
            SIHD_LOG(error, "DevMqttClient: could not publish '{}': {}", publication.name, published.error().message);
    }
}

} // namespace sihd::mqtt
