#include "mqtt_test_helpers.hpp"

#include <algorithm>

#include <sihd/net/IpAddr.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/time.hpp>

using namespace sihd::crypto;
using namespace sihd::net;
using namespace sihd::sys;
using namespace sihd::util;

namespace test
{

namespace
{

constexpr int tls_accept_timeout_ms = 5000;

// MQTT 3.1.1 control packet types: high nibble of the first byte of a packet
constexpr uint8_t type_connect = 1;
constexpr uint8_t type_publish = 3;
constexpr uint8_t type_pubrec = 5;
constexpr uint8_t type_pubrel = 6;
constexpr uint8_t type_pubcomp = 7;
constexpr uint8_t type_subscribe = 8;
constexpr uint8_t type_unsubscribe = 10;
constexpr uint8_t type_pingreq = 12;
constexpr uint8_t type_disconnect = 14;

// first byte of the packets the broker sends
constexpr uint8_t header_connack = 0x20;
constexpr uint8_t header_publish = 0x30;
constexpr uint8_t header_puback = 0x40;
constexpr uint8_t header_pubrec = 0x50;
// bits 3-0 of a PUBREL are 0010
constexpr uint8_t header_pubrel = 0x62;
constexpr uint8_t header_pubcomp = 0x70;
constexpr uint8_t header_suback = 0x90;
constexpr uint8_t header_unsuback = 0xB0;
constexpr uint8_t header_pingresp = 0xD0;
constexpr uint8_t header_disconnect = 0xE0;

constexpr uint8_t level_v5 = 5;

// v5 property identifiers of a CONNECT
constexpr uint8_t property_session_expiry = 0x11;
constexpr uint8_t property_client_receive_maximum = 0x21;

// v5 property identifiers of a CONNACK
constexpr char property_receive_maximum = 0x21;
constexpr char property_maximum_qos = 0x24;
constexpr char property_retain_available = 0x25;
constexpr char property_maximum_packet_size = 0x27;

// v5 property identifiers of a PUBLISH
constexpr uint8_t property_message_expiry = 0x02;
constexpr uint8_t property_content_type = 0x03;
constexpr uint8_t property_response_topic = 0x08;
constexpr uint8_t property_correlation_data = 0x09;
constexpr uint8_t property_user = 0x26;

// v5 UNSUBACK reason code: no subscription existed
constexpr char reason_no_subscription = 0x11;

// CONNECT flags byte
constexpr uint8_t flag_clean_start = 0x02;
constexpr uint8_t flag_will = 0x04;
constexpr uint8_t flag_will_retain = 0x20;
constexpr uint8_t flag_password = 0x40;
constexpr uint8_t flag_username = 0x80;

// SUBACK return code of 3.1.1: filter refused
constexpr char suback_refused = static_cast<char>(0x80);

uint16_t read_uint16(std::string_view & body)
{
    if (body.size() < 2)
        return 0;
    const auto value = static_cast<uint16_t>((static_cast<uint8_t>(body[0]) << 8) | static_cast<uint8_t>(body[1]));
    body.remove_prefix(2);
    return value;
}

// MQTT string: two bytes of big endian length, then the bytes
std::string read_string(std::string_view & body)
{
    const size_t length = std::min<size_t>(read_uint16(body), body.size());
    std::string value(body.substr(0, length));
    body.remove_prefix(length);
    return value;
}

uint8_t read_byte(std::string_view & body)
{
    if (body.empty())
        return 0;
    const auto value = static_cast<uint8_t>(body.front());
    body.remove_prefix(1);
    return value;
}

std::string uint16_bytes(uint16_t value)
{
    return {static_cast<char>(value >> 8), static_cast<char>(value & 0xFF)};
}

// v5 properties: their length as a variable byte integer, then the bytes
std::string_view read_properties(std::string_view & body)
{
    size_t length = 0;
    int shift = 0;
    uint8_t byte = 0x80;
    while ((byte & 0x80) != 0 && !body.empty())
    {
        byte = read_byte(body);
        length |= static_cast<size_t>(byte & 0x7F) << shift;
        shift += 7;
    }
    const std::string_view properties = body.substr(0, length);
    body.remove_prefix(properties.size());
    return properties;
}

void skip_properties(std::string_view & body)
{
    (void)read_properties(body);
}

std::optional<uint32_t> decode_session_expiry(std::string_view bytes)
{
    while (!bytes.empty())
    {
        switch (read_byte(bytes))
        {
            case property_session_expiry:
            {
                // four bytes of big endian seconds
                const uint32_t high = read_uint16(bytes);
                return (high << 16) | read_uint16(bytes);
            }
            case property_client_receive_maximum:
                (void)read_uint16(bytes);
                break;
            default:
                return std::nullopt;
        }
    }
    return std::nullopt;
}

sihd::mqtt::Properties decode_properties(std::string_view bytes)
{
    sihd::mqtt::Properties properties;
    while (!bytes.empty())
    {
        switch (read_byte(bytes))
        {
            case property_message_expiry:
            {
                // four bytes of big endian seconds
                const uint32_t high = read_uint16(bytes);
                const uint32_t seconds = (high << 16) | read_uint16(bytes);
                properties.message_expiry = Duration(time::sec(seconds));
                break;
            }
            case property_content_type:
                properties.content_type = read_string(bytes);
                break;
            case property_response_topic:
                properties.response_topic = read_string(bytes);
                break;
            case property_correlation_data:
            {
                const std::string data = read_string(bytes);
                properties.correlation_data.assign(data.begin(), data.end());
                break;
            }
            case property_user:
            {
                std::string name = read_string(bytes);
                std::string value = read_string(bytes);
                properties.user_properties.emplace_back(std::move(name), std::move(value));
                break;
            }
            default:
                // no other one is sent by the client: kept visible to the assertions
                properties.user_properties.emplace_back("unknown property", "");
                return properties;
        }
    }
    return properties;
}

} // namespace

FakeBroker::FakeBroker(): _server("fake-broker"), _worker([this] { return _server.start(); }) {}

bool make_certificate(Certificate & certificate,
                      PrivateKey & key,
                      const std::string & path,
                      const std::vector<std::string> & alt_names)
{
    CertOptions options;
    options.common_name = "localhost";
    options.subject_alt_names = alt_names;
    return key.generate_ec() && certificate.generate_self_signed(key, options) && certificate.save_pem(path);
}

void MessageLog::log(const LogInfo &, std::string_view msg)
{
    {
        auto lock = _waitable.guard();
        _messages.emplace_back(msg);
    }
    _waitable.notify_all();
}

bool MessageLog::contains(const std::string & message)
{
    auto lock = _waitable.guard();
    return std::ranges::any_of(_messages, [&](const std::string & logged) { return logged.ends_with(message); });
}

bool MessageLog::wait(const std::string & message)
{
    // a debug build prefixes a logged error with its function and line
    return _waitable.wait_for(Duration(time::sec(5)), [&] {
        return std::ranges::any_of(_messages, [&](const std::string & logged) { return logged.ends_with(message); });
    });
}

FakeBroker::~FakeBroker()
{
    if (!_worker.is_worker_started())
        return;
    // wakes a server thread blocked on the client
    this->cut_client();
    _server.stop();
    _worker.stop_worker();
}

void FakeBroker::set_tls_context(const sihd::crypto::TlsContext & context)
{
    _tls_context = context;
}

void FakeBroker::refuse_connect(uint8_t code)
{
    _connack_code = code;
}

void FakeBroker::refuse_filter(const std::string & filter, uint8_t reason_code)
{
    auto lock = _waitable.guard();
    _refused_filters.insert_or_assign(filter, reason_code);
}

void FakeBroker::withhold_pubacks(size_t count)
{
    _withheld_pubacks = count;
}

void FakeBroker::set_maximum_qos(uint8_t qos)
{
    _properties += {property_maximum_qos, static_cast<char>(qos)};
}

void FakeBroker::refuse_retain()
{
    _properties += {property_retain_available, '\0'};
}

void FakeBroker::set_maximum_packet_size(uint32_t size)
{
    _properties += property_maximum_packet_size;
    _properties += uint16_bytes(static_cast<uint16_t>(size >> 16)) + uint16_bytes(static_cast<uint16_t>(size));
}

void FakeBroker::set_receive_maximum(uint16_t count)
{
    _properties += property_receive_maximum;
    _properties += uint16_bytes(count);
}

void FakeBroker::follow_connack_with_malformed_packet()
{
    // PINGRESP (0xD0) with a reserved flag, remaining length 0
    _after_connack = std::string {'\xD1', '\0'};
}

void FakeBroker::keep_sessions()
{
    _keep_sessions = true;
}

size_t FakeBroker::publish_to_sessions(const std::string & topic, const std::string & payload)
{
    auto lock = _waitable.guard();
    size_t kept = 0;
    for (auto & [client_id, session] : _sessions)
    {
        if (client_id == _session_id || !session.granted.contains(topic))
            continue;
        session.kept.push_back({topic, payload, 1});
        ++kept;
    }
    return kept;
}

void FakeBroker::forget_sessions()
{
    auto lock = _waitable.guard();
    _sessions.clear();
}

bool FakeBroker::_open_session(const BrokerConnect & connect)
{
    auto lock = _waitable.guard();
    if (connect.clean_start)
        _sessions.erase(connect.client_id);
    _session_id.clear();
    if (!_keep_sessions || connect.session_expiry.value_or(0) == 0 || _connack_code != 0)
        return false;
    const auto [it, created] = _sessions.try_emplace(connect.client_id);
    _session_id = connect.client_id;
    _granted = it->second.granted;
    return !created;
}

std::string FakeBroker::_kept_packets()
{
    auto lock = _waitable.guard();
    const auto it = _sessions.find(_session_id);
    if (it == _sessions.end())
        return "";
    std::string packets;
    for (const BrokerPublish & publication : it->second.kept)
    {
        // topic, message id, then in v5 an empty property list, then the payload
        std::string body = uint16_bytes(static_cast<uint16_t>(publication.topic.size())) + publication.topic;
        body += uint16_bytes(++_next_message_id);
        body += std::string(_level == level_v5 ? 1 : 0, '\0') + publication.payload;
        // bits 2-1 of the PUBLISH flags: QoS 1
        packets += this->_packet(header_publish | 0x02, body);
    }
    it->second.kept.clear();
    return packets;
}

void FakeBroker::refuse_publications(uint8_t reason_code)
{
    _puback_code = reason_code;
}

void FakeBroker::speak_311_only()
{
    _only_311 = true;
}

void FakeBroker::disconnect_client(uint8_t reason_code)
{
    auto lock = _waitable.guard();
    _disconnect_code = reason_code;
}

void FakeBroker::stay_silent()
{
    _silent = true;
}

void FakeBroker::answer_again()
{
    _silent = false;
}

bool FakeBroker::start()
{
    if (!_server.open_and_bind(IpAddr::localhost(0)))
        return false;
    _port = _server.socket().local_port().value_or(0);
    _server.set_server_handler(this);
    _server.set_poll_timeout(1);
    return _worker.start_sync_worker("fake-broker") && _server.wait_ready(Duration(time::sec(5)));
}

int FakeBroker::port() const
{
    return _port;
}

void FakeBroker::cut_client()
{
    std::lock_guard lock(_client_mutex);
    if (_client)
        (void)_client->shutdown();
}

size_t FakeBroker::count(BrokerEvent event)
{
    auto lock = _waitable.guard();
    return _counts[event];
}

bool FakeBroker::wait(BrokerEvent event, size_t expected_count)
{
    return _waitable.wait_for(Duration(time::sec(5)), [&] { return _counts[event] >= expected_count; });
}

std::vector<BrokerConnect> FakeBroker::connects()
{
    auto lock = _waitable.guard();
    return _connects;
}

std::vector<std::string> FakeBroker::subscriptions()
{
    auto lock = _waitable.guard();
    return _subscriptions;
}

std::vector<std::string> FakeBroker::unsubscriptions()
{
    auto lock = _waitable.guard();
    return _unsubscriptions;
}

std::vector<BrokerPublish> FakeBroker::publications()
{
    auto lock = _waitable.guard();
    return _publications;
}

void FakeBroker::reset_client()
{
    _reset_requested = true;
}

void FakeBroker::publish(const std::string & topic, const std::string & payload)
{
    auto lock = _waitable.guard();
    _outgoing.push_back({topic, payload});
}

void FakeBroker::publish_qos2(const std::string & topic, const std::string & payload, uint16_t message_id, bool dup)
{
    auto lock = _waitable.guard();
    _outgoing_qos2.push_back({BrokerPublish {topic, payload, 2}, message_id, dup});
}

void FakeBroker::release(uint16_t message_id)
{
    auto lock = _waitable.guard();
    _outgoing_qos2.push_back({std::nullopt, message_id});
}

void FakeBroker::_send_qos2(const Qos2Send & send)
{
    if (!send.publication)
    {
        this->_send(header_pubrel, uint16_bytes(send.message_id));
        return;
    }
    const BrokerPublish & publication = *send.publication;
    // topic, message id, then in v5 an empty property list, then the payload
    std::string body = uint16_bytes(static_cast<uint16_t>(publication.topic.size())) + publication.topic;
    body += uint16_bytes(send.message_id);
    body += std::string(_level == level_v5 ? 1 : 0, '\0') + publication.payload;
    // PUBLISH flags: bit 3 DUP, bits 2-1 QoS 2
    this->_send(static_cast<uint8_t>(header_publish | 0x04 | (send.dup ? 0x08 : 0)), body);
}

void FakeBroker::handle_no_activity(INetServer *server, time::UnixTime)
{
    std::vector<BrokerPublish> outgoing;
    std::vector<Qos2Send> outgoing_qos2;
    std::optional<uint8_t> disconnect_code;
    {
        auto lock = _waitable.guard();
        outgoing.swap(_outgoing);
        outgoing_qos2.swap(_outgoing_qos2);
        disconnect_code.swap(_disconnect_code);
    }
    for (const BrokerPublish & publication : outgoing)
    {
        const std::string header = uint16_bytes(static_cast<uint16_t>(publication.topic.size()));
        // v5: an empty property list before the payload
        const std::string properties(_level == level_v5 ? 1 : 0, '\0');
        this->_send(header_publish, header + publication.topic + properties + publication.payload);
    }
    for (const Qos2Send & send : outgoing_qos2)
        this->_send_qos2(send);
    // DISCONNECT of v5: reason code, empty property list
    if (disconnect_code)
        this->_send(header_disconnect, std::string {static_cast<char>(*disconnect_code), '\0'});

    if (!_reset_requested.exchange(false) || !_client)
        return;
    const struct linger abortive = {.l_onoff = 1, .l_linger = 0};
    (void)os::setsockopt(_client->socket(), SOL_SOCKET, SO_LINGER, &abortive, sizeof(abortive));
    this->_drop(server);
}

void FakeBroker::handle_activity(INetServer *, time::UnixTime) {}

void FakeBroker::handle_client_write(INetServer *, int) {}

void FakeBroker::handle_after_activity(INetServer *) {}

void FakeBroker::handle_new_client(INetServer *server)
{
    auto accepted = server->accept_client();
    if (!accepted)
        return;
    this->_drop(server);
    {
        std::lock_guard lock(_client_mutex);
        _client = std::make_unique<Socket>(accepted.value(), true);
    }
    if (_tls_context)
    {
        _tls = std::make_unique<TlsConnection>();
        if (!_tls->init(*_tls_context, *_client) || !_tls->accept(tls_accept_timeout_ms))
        {
            this->_drop(server);
            return;
        }
    }
    server->add_client_read(accepted.value());
}

void FakeBroker::handle_client_read(INetServer *server, int socket)
{
    if (!_client || _client->socket() != socket)
        return;
    if (!this->_read())
    {
        this->_drop(server);
        return;
    }
    this->_consume_packets();
    if (_drop_requested)
        this->_drop(server);
}

bool FakeBroker::_read()
{
    std::array<char, 4096> chunk;
    bool more = true;
    while (more)
    {
        const Result<size_t> received = _tls ? _tls->read(chunk.data(), chunk.size())
                                             : _client->receive(chunk.data(), chunk.size());
        if (!received || received.value() == 0)
            return false;
        _buffer.append(chunk.data(), received.value());
        more = _tls && _tls->pending();
    }
    return true;
}

void FakeBroker::_drop(INetServer *server)
{
    _drop_requested = false;
    _buffer.clear();
    _granted.clear();
    _forwarded_qos2.clear();
    {
        auto lock = _waitable.guard();
        _session_id.clear();
    }
    if (!_client)
        return;
    server->remove_client_read(_client->socket());
    _tls.reset();
    {
        std::lock_guard lock(_client_mutex);
        _client.reset();
    }
    this->_signal(BrokerEvent::closed);
}

void FakeBroker::_consume_packets()
{
    while (_buffer.size() >= 2)
    {
        // "remaining length": 7 bits per byte, least significant first, high bit set when another byte follows
        size_t length = 0;
        size_t header_size = 1;
        int shift = 0;
        bool complete = false;
        while (!complete && header_size < _buffer.size() && header_size <= 4)
        {
            const auto byte = static_cast<uint8_t>(_buffer[header_size]);
            length |= static_cast<size_t>(byte & 0x7F) << shift;
            complete = (byte & 0x80) == 0;
            shift += 7;
            ++header_size;
        }
        if (!complete || _buffer.size() < header_size + length)
            return;

        const std::string packet = _buffer.substr(0, header_size + length);
        _buffer.erase(0, header_size + length);
        this->_handle_packet(static_cast<uint8_t>(packet[0]), std::string_view(packet).substr(header_size));
    }
}

void FakeBroker::_handle_packet(uint8_t header, std::string_view body)
{
    switch (header >> 4)
    {
        case type_connect:
            this->_on_connect(body);
            break;
        case type_publish:
            this->_on_publish(header, body);
            break;
        case type_pubrec:
            if (const uint16_t message_id = read_uint16(body); _forwarded_qos2.erase(message_id) != 0)
                this->_send(header_pubrel, uint16_bytes(message_id));
            this->_signal(BrokerEvent::pubrec);
            break;
        case type_pubrel:
            this->_send(header_pubcomp, uint16_bytes(read_uint16(body)));
            break;
        case type_pubcomp:
            this->_signal(BrokerEvent::pubcomp);
            break;
        case type_subscribe:
            this->_on_subscribe(body);
            break;
        case type_unsubscribe:
            this->_on_unsubscribe(body);
            break;
        case type_pingreq:
            this->_send(header_pingresp, "");
            break;
        case type_disconnect:
            this->_signal(BrokerEvent::disconnect);
            break;
        default:
            break;
    }
}

void FakeBroker::_on_connect(std::string_view body)
{
    BrokerConnect connect;
    (void)read_string(body);         // protocol name "MQTT"
    connect.level = read_byte(body); // protocol level
    _level = connect.level;
    const uint8_t flags = read_byte(body);
    connect.clean_start = flags & flag_clean_start;
    connect.keepalive = read_uint16(body);
    if (_level == level_v5)
        connect.session_expiry = decode_session_expiry(read_properties(body));
    connect.client_id = read_string(body);
    if (flags & flag_will)
    {
        if (_level == level_v5)
            skip_properties(body);
        connect.will_topic = read_string(body);
        connect.will_payload = read_string(body);
        connect.will_retain = flags & flag_will_retain;
    }

    if (flags & flag_username)
        connect.username = read_string(body);
    if (flags & flag_password)
        connect.password = read_string(body);

    const bool session_present = this->_open_session(connect);
    {
        auto lock = _waitable.guard();
        _connects.push_back(std::move(connect));
    }
    this->_signal(BrokerEvent::connect);

    if (_silent)
        return;

    if (_level == level_v5 && _only_311)
    {
        // return code 1: unacceptable protocol version
        this->_send(header_connack, std::string {'\0', '\x01'});
        _drop_requested = true;
        return;
    }

    // CONNACK: acknowledge flags (bit 0: session present), then the return code
    std::string reply {session_present ? '\x01' : '\0', static_cast<char>(_connack_code)};
    if (_level == level_v5)
        // property length, then the properties: one byte is enough for the length
        reply += static_cast<char>(_properties.size()) + _properties;
    this->_send(header_connack, reply, this->_kept_packets() + _after_connack);
    _drop_requested = _connack_code != 0;
}

void FakeBroker::_on_subscribe(std::string_view body)
{
    std::string reply = uint16_bytes(read_uint16(body));
    if (_level == level_v5)
    {
        skip_properties(body);
        reply += '\0'; // no property
    }
    while (!body.empty())
    {
        const std::string filter = read_string(body);
        const int qos = read_byte(body) & 0x03; // bits 1-0 of the subscription options
        std::optional<uint8_t> refusal;
        {
            auto lock = _waitable.guard();
            const auto it = _refused_filters.find(filter);
            if (it != _refused_filters.end())
                refusal = it->second;
        }

        if (!refusal)
        {
            _granted[filter] = qos;
            {
                auto lock = _waitable.guard();
                if (!_session_id.empty())
                    _sessions[_session_id].granted[filter] = qos;
            }
            reply += static_cast<char>(qos);
        }
        else
            reply += _level == level_v5 ? static_cast<char>(*refusal) : suback_refused;

        {
            auto lock = _waitable.guard();
            _subscriptions.push_back(filter);
        }
        this->_signal(BrokerEvent::subscribe);
    }
    this->_send(header_suback, reply);
}

void FakeBroker::_on_unsubscribe(std::string_view body)
{
    const uint16_t message_id = read_uint16(body);
    if (_level == level_v5)
        skip_properties(body);
    const std::string filter = read_string(body);
    const bool subscribed = _granted.erase(filter) != 0;
    {
        auto lock = _waitable.guard();
        if (!_session_id.empty())
            _sessions[_session_id].granted.erase(filter);
        _unsubscriptions.push_back(filter);
    }
    this->_signal(BrokerEvent::unsubscribe);
    std::string reply = uint16_bytes(message_id);
    if (_level == level_v5)
        reply += {'\0', subscribed ? '\0' : reason_no_subscription}; // no property, reason code
    this->_send(header_unsuback, reply);
}

void FakeBroker::_on_publish(uint8_t header, std::string_view body)
{
    BrokerPublish publication;
    // PUBLISH flags: bits 2-1 QoS, bit 0 retain
    publication.qos = (header >> 1) & 0x03;
    publication.retain = header & 0x01;
    publication.topic = read_string(body);
    const uint16_t message_id = publication.qos > 0 ? read_uint16(body) : 0;
    // as received, their length first: forwarded unchanged
    std::string_view properties;
    if (_level == level_v5)
    {
        const std::string_view start = body;
        publication.properties = decode_properties(read_properties(body));
        properties = start.substr(0, start.size() - body.size());
    }
    publication.payload = body;
    {
        auto lock = _waitable.guard();
        _publications.push_back(publication);
    }
    this->_signal(BrokerEvent::publish);

    const bool refused = _level == level_v5 && _puback_code != 0;
    if (publication.qos == 1 && _withheld_pubacks > 0)
        --_withheld_pubacks;
    else if (publication.qos == 1)
    {
        std::string reply = uint16_bytes(message_id);
        if (refused)
            reply += {static_cast<char>(_puback_code), '\0'}; // reason code, no property
        this->_send(header_puback, reply);
    }
    else if (publication.qos == 2)
        this->_send(header_pubrec, uint16_bytes(message_id));
    if (refused)
        return;

    const auto subscription = _granted.find(publication.topic);
    if (subscription == _granted.end())
        return;
    const int qos = std::min(publication.qos, subscription->second);
    std::string forwarded = uint16_bytes(static_cast<uint16_t>(publication.topic.size())) + publication.topic;
    if (qos > 0)
        forwarded += uint16_bytes(++_next_message_id);
    if (qos == 2)
        _forwarded_qos2.insert(_next_message_id);
    forwarded += properties;
    forwarded += publication.payload;
    this->_send(static_cast<uint8_t>(header_publish | (qos << 1)), forwarded);
}

std::string FakeBroker::_packet(uint8_t header, std::string_view body)
{
    std::string packet(1, static_cast<char>(header));
    size_t length = body.size();
    // "remaining length": all bytes but the last carry the high bit
    for (; length > 0x7F; length >>= 7)
        packet += static_cast<char>((length & 0x7F) | 0x80);
    packet += static_cast<char>(length);
    packet += body;
    return packet;
}

void FakeBroker::_send(uint8_t header, std::string_view body, std::string_view trailing)
{
    if (!_client)
        return;
    std::string packet = this->_packet(header, body);
    packet += trailing;

    if (_tls)
        (void)_tls->write(packet.data(), packet.size());
    else
        (void)_client->send_all({packet.data(), packet.size()});
}

void FakeBroker::_signal(BrokerEvent event)
{
    {
        auto lock = _waitable.guard();
        ++_counts[event];
    }
    _waitable.notify_all();
}

} // namespace test
