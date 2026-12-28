#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>

#include <fmt/format.h>

#include <sihd/mqtt/MqttClient.hpp>
#include <sihd/sys/BrokenPipeGuard.hpp>
#include <sihd/util/AtExit.hpp>
#include <sihd/util/IRunnable.hpp>
#include <sihd/util/Stopwatch.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/time.hpp>

#include "mosquitto_include.hpp"

using namespace sihd::util;
using enum sihd::util::ErrorCode;

namespace sihd::util
{
template <>
struct ErrorResolver<mosq_err_t>
{
        static ErrorCode code(mosq_err_t native)
        {
            switch (native)
            {
                case MOSQ_ERR_NOMEM:
                    return ErrorCode::out_of_memory;
                case MOSQ_ERR_INVAL:
                case MOSQ_ERR_MALFORMED_UTF8:
                    return ErrorCode::invalid_argument;
                case MOSQ_ERR_NO_CONN:
                case MOSQ_ERR_CONN_LOST:
                    return ErrorCode::closed;
                case MOSQ_ERR_KEEPALIVE:
                    return ErrorCode::timeout;
                case MOSQ_ERR_EAI:
                    return ErrorCode::not_found;
                case MOSQ_ERR_PAYLOAD_SIZE:
                case MOSQ_ERR_OVERSIZE_PACKET:
                    return ErrorCode::overflow;
                case MOSQ_ERR_NOT_SUPPORTED:
                case MOSQ_ERR_QOS_NOT_SUPPORTED:
                    return ErrorCode::not_supported;
                default:
                    return ErrorCode::io_error;
            }
        }
};
} // namespace sihd::util

namespace sihd::mqtt
{

namespace
{

// MQTT_MAX_PAYLOAD: the largest "remaining length" four variable length bytes can hold
constexpr size_t max_payload_size = 268435455;
// SUBACK codes from this one on are refusals: 0x80 alone in 3.1.1, the error reason codes in v5
constexpr int first_error_code = 0x80;
constexpr Duration drop_bound(time::sec(1));
constexpr int drop_slice_ms = 10;
// MQTT strings and binary data carry their length on two bytes
constexpr size_t max_field_size = std::numeric_limits<uint16_t>::max();

struct Will
{
        std::string topic;
        std::string payload;
        Qos qos = Qos::at_most_once;
        bool retain = false;
};

struct GlobalCleanup: public IRunnable
{
        bool run() override
        {
            mosquitto_lib_cleanup();
            return true;
        }
};

std::unexpected<Error> err(ErrorCode code, std::string message)
{
    return std::unexpected(Error(code, std::move(message)));
}

Result<void> check(int rc, std::string_view what)
{
    if (rc == MOSQ_ERR_SUCCESS)
        return {};
    const int errno_value = errno;
    const auto native = static_cast<mosq_err_t>(rc);
    if (native == MOSQ_ERR_ERRNO && errno_value != 0)
        return err(error_errno(errno_value), fmt::format("{}: {}", what, std::system_category().message(errno_value)));
    return std::unexpected(Error(native, "{}: {}", what, mosquitto_strerror(rc)));
}

// v5 reason codes of CONNACK, SUBACK and DISCONNECT
ErrorCode reason_error(int code, ErrorCode otherwise)
{
    switch (code)
    {
        case MQTT_RC_UNSUPPORTED_PROTOCOL_VERSION:
            return not_supported;
        case MQTT_RC_CLIENTID_NOT_VALID:
            return invalid_argument;
        case MQTT_RC_BAD_USERNAME_OR_PASSWORD:
        case MQTT_RC_NOT_AUTHORIZED:
        case MQTT_RC_BANNED:
            return permission_denied;
        case MQTT_RC_SERVER_UNAVAILABLE:
        case MQTT_RC_SERVER_BUSY:
            return closed;
        default:
            return otherwise;
    }
}

Error connack_error(Protocol protocol, int code)
{
    if (protocol == Protocol::v5)
        return Error(reason_error(code, io_error), fmt::format("mqtt connect: {}", mosquitto_reason_string(code)));

    ErrorCode error_code = io_error;
    // CONNACK return codes of MQTT 3.1.1
    switch (code)
    {
        case 1: // unacceptable protocol version
            error_code = not_supported;
            break;
        case 2: // identifier rejected
            error_code = invalid_argument;
            break;
        case 3: // server unavailable
            error_code = closed;
            break;
        case 4: // bad user name or password
        case 5: // not authorized
            error_code = permission_denied;
            break;
        default:
            break;
    }
    return Error(error_code, fmt::format("mqtt connect: {}", mosquitto_connack_string(code)));
}

class PropertyList
{
    public:
        PropertyList() = default;
        ~PropertyList() { mosquitto_property_free_all(&_head); }

        PropertyList(const PropertyList &) = delete;
        PropertyList & operator=(const PropertyList &) = delete;

        // the mosquitto_property_add_* functions append to it
        mosquitto_property **out() { return &_head; }
        const mosquitto_property *get() const { return _head; }

    private:
        mosquitto_property *_head = nullptr;
};

// libmosquitto cuts a longer string, stops at a NUL and does not check the value of a user property
Result<void> check_text(const std::string & text, std::string_view what)
{
    if (text.size() > max_field_size
        || mosquitto_validate_utf8(text.c_str(), static_cast<int>(text.size())) != MOSQ_ERR_SUCCESS)
        return err(invalid_argument, fmt::format("mqtt publish: invalid {}", what));
    return {};
}

Result<void> add_text(PropertyList & list, int identifier, const std::string & text, std::string_view what)
{
    if (text.empty())
        return {};
    auto checked = check_text(text, what);
    SIHD_UNEXPECTED_RETURN(checked);
    return check(mosquitto_property_add_string(list.out(), identifier, text.c_str()), what);
}

// whole seconds of a duration not negative, a fraction rounded up, none over the 32 bits of the protocol
std::optional<uint32_t> expiry_seconds(Duration expiry)
{
    const int64_t second = time::sec(1);
    const int64_t nanoseconds = expiry.get();
    const int64_t seconds = nanoseconds / second + (nanoseconds % second != 0 ? 1 : 0);
    if (seconds > std::numeric_limits<uint32_t>::max())
        return std::nullopt;
    return static_cast<uint32_t>(seconds);
}

Result<void> add_expiry(PropertyList & list, Duration expiry)
{
    if (expiry < Duration(time::sec(1)))
        return err(invalid_argument, "mqtt publish: message expiry under one second");

    const std::optional<uint32_t> seconds = expiry_seconds(expiry);
    if (!seconds)
        return err(invalid_argument, "mqtt publish: message expiry over 32 bits of seconds");
    return check(mosquitto_property_add_int32(list.out(), MQTT_PROP_MESSAGE_EXPIRY_INTERVAL, *seconds),
                 "message expiry");
}

Result<void> fill_properties(PropertyList & list, const Properties & properties)
{
    if (properties.message_expiry)
    {
        auto added = add_expiry(list, *properties.message_expiry);
        SIHD_UNEXPECTED_RETURN(added);
    }

    if (!properties.response_topic.empty()
        && mosquitto_pub_topic_check(properties.response_topic.c_str()) != MOSQ_ERR_SUCCESS)
        return err(invalid_argument, "mqtt publish: wildcard or too long response topic");
    auto response = add_text(list, MQTT_PROP_RESPONSE_TOPIC, properties.response_topic, "response topic");
    SIHD_UNEXPECTED_RETURN(response);

    const std::vector<uint8_t> & correlation = properties.correlation_data;
    if (correlation.size() > max_field_size)
        return err(invalid_argument, fmt::format("mqtt publish: correlation data of {} bytes", correlation.size()));
    if (!correlation.empty())
    {
        auto added = check(mosquitto_property_add_binary(list.out(),
                                                         MQTT_PROP_CORRELATION_DATA,
                                                         correlation.data(),
                                                         static_cast<uint16_t>(correlation.size())),
                           "correlation data");
        SIHD_UNEXPECTED_RETURN(added);
    }

    auto content = add_text(list, MQTT_PROP_CONTENT_TYPE, properties.content_type, "content type");
    SIHD_UNEXPECTED_RETURN(content);

    for (const auto & [name, value] : properties.user_properties)
    {
        auto checked_name = check_text(name, "user property name");
        SIHD_UNEXPECTED_RETURN(checked_name);
        auto checked_value = check_text(value, "user property value");
        SIHD_UNEXPECTED_RETURN(checked_value);
        auto added = check(
            mosquitto_property_add_string_pair(list.out(), MQTT_PROP_USER_PROPERTY, name.c_str(), value.c_str()),
            "user property");
        SIHD_UNEXPECTED_RETURN(added);
    }
    return {};
}

// libmosquitto gives a null pointer for an empty string
std::string property_text(const char *text, uint16_t length)
{
    return text == nullptr ? std::string() : std::string(text, length);
}

Properties read_properties(const mosquitto_property *list)
{
    Properties properties;
    for (const mosquitto_property *item = list; item != nullptr; item = mosquitto_property_next(item))
    {
        switch (mosquitto_property_identifier(item))
        {
            case MQTT_PROP_MESSAGE_EXPIRY_INTERVAL:
                properties.message_expiry = Duration(time::sec(mosquitto_property_int32_value(item)));
                break;
            case MQTT_PROP_RESPONSE_TOPIC:
                properties.response_topic = property_text(mosquitto_property_string_value(item),
                                                          mosquitto_property_string_value_length(item));
                break;
            case MQTT_PROP_CORRELATION_DATA:
            {
                const auto *data = static_cast<const uint8_t *>(mosquitto_property_binary_value(item));
                if (data != nullptr)
                    properties.correlation_data.assign(data, data + mosquitto_property_binary_value_length(item));
                break;
            }
            case MQTT_PROP_CONTENT_TYPE:
                properties.content_type = property_text(mosquitto_property_string_value(item),
                                                        mosquitto_property_string_value_length(item));
                break;
            case MQTT_PROP_USER_PROPERTY:
                properties.user_properties.emplace_back(
                    property_text(mosquitto_property_string_name(item), mosquitto_property_string_name_length(item)),
                    property_text(mosquitto_property_string_value(item), mosquitto_property_string_value_length(item)));
                break;
            default:
                break;
        }
    }
    return properties;
}

// bytes of the variable length integer of MQTT: 7 bits of the value in each
size_t varint_size(size_t value)
{
    size_t size = 1;
    for (; value > 0x7F; value >>= 7)
        ++size;
    return size;
}

// libmosquitto does not export its own count: identifier byte, then the value, strings after a two bytes length
size_t properties_size(const Properties & properties)
{
    size_t size = properties.message_expiry ? 1 + sizeof(uint32_t) : 0;
    if (!properties.response_topic.empty())
        size += 3 + properties.response_topic.size();
    if (!properties.correlation_data.empty())
        size += 3 + properties.correlation_data.size();
    if (!properties.content_type.empty())
        size += 3 + properties.content_type.size();
    for (const auto & [name, value] : properties.user_properties)
        size += 5 + name.size() + value.size();
    return size;
}

// size of a v5 PUBLISH on the wire, what the maximum packet size of the broker bounds
size_t publish_packet_size(size_t topic_size, size_t payload_size, Qos qos, const Properties & properties)
{
    const size_t property_bytes = properties_size(properties);
    // topic length on two bytes, topic, message id of QoS 1 and 2, properties and their length, payload
    const size_t remaining = 2 + topic_size + (qos != Qos::at_most_once ? 2 : 0) + varint_size(property_bytes)
                             + property_bytes + payload_size;
    // packet type byte, then the remaining length
    return 1 + varint_size(remaining) + remaining;
}

// mosquitto_lib_init() is not thread-safe. A failed init is not sticky, the next connect retries
Result<void> global_init()
{
    static std::mutex mutex;
    static bool initialized = false;
    std::lock_guard lock(mutex);
    if (initialized)
        return {};
    auto inited = check(mosquitto_lib_init(), "mosquitto_lib_init");
    SIHD_UNEXPECTED_RETURN(inited);
    if (util::atexit::install())
        util::atexit::add_handler(new GlobalCleanup());
    else
        std::atexit([] { mosquitto_lib_cleanup(); });
    initialized = true;
    return {};
}

const char *or_null(const std::string & str)
{
    return str.empty() ? nullptr : str.c_str();
}

} // namespace

struct MqttClient::Impl
{
        Impl(const std::string & id, AMqttHandler & handler_ref): handler(handler_ref), client_id(id) {}

        AMqttHandler & handler;
        const std::string client_id;
        std::string username;
        std::string password;
        sihd::crypto::TlsContext tls_context;
        std::optional<Will> will;
        int keepalive_seconds = 60;
        Protocol protocol = Protocol::v311;
        // 0: clean start and no session
        uint32_t session_expiry_seconds = 0;

        std::mutex mutex;
        mosquitto *mosq = nullptr;
        bool connected = false;
        // of the last accepted CONNACK
        bool session_present = false;

        // what the v5 CONNACK says: libmosquitto would drop the flag without an error
        bool retain_available = true;
        // of the v5 CONNACK, 0 without one: libmosquitto keeps a QoS 1 message it then finds too large
        uint32_t maximum_packet_size = 0;
        // disconnect() asked: what is published now would be queued behind the DISCONNECT and lost
        bool closing = false;
        // connect() runs the resolver without the mutex: the handle is its own until it is done
        bool connecting = false;
        // attempt abandoned on a kept handle: its socket may still be pending
        bool dropped = false;
        std::map<int, std::string> pending_subscriptions;

        // owner thread only
        bool in_loop = false;
        // a CONNACK accepted the current attempt
        bool accepted = false;
        // closing, as it was when the connection ended
        bool closing_at_disconnect = false;
        std::optional<int> refused_code;
        // first cause given to the disconnect callback: a v5 reason code when the server sent a DISCONNECT
        std::optional<int> disconnect_code;
        std::exception_ptr exception;

        void refuse_in_hook() const
        {
            if (in_loop)
                throw std::logic_error("MqttClient: connect, loop and close cannot be called from a hook");
        }

        void refuse_with_handle() const
        {
            if (mosq != nullptr)
                throw std::logic_error("MqttClient: cannot configure before close()");
        }

        bool can_send() const { return connected && !closing; }

        void forget_connection()
        {
            connected = false;
            pending_subscriptions.clear();
        }

        void destroy_handle()
        {
            std::lock_guard lock(mutex);
            if (mosq != nullptr)
            {
                const sihd::sys::BrokenPipeGuard broken_pipe_guard;
                mosquitto_destroy(mosq);
            }
            mosq = nullptr;
            this->forget_connection();
        }

        // ends the attempt without destroying the handle, which holds the unacknowledged messages
        void drop_attempt()
        {
            {
                std::lock_guard lock(mutex);
                dropped = true;
                (void)mosquitto_disconnect(mosq);
            }
            const sihd::sys::BrokenPipeGuard broken_pipe_guard;
            const Stopwatch watch;
            // best effort: a socket still pending after the bound is closed by the next connect() or close()
            while (mosquitto_socket(mosq) >= 0 && watch.time() < drop_bound)
            {
                if (mosquitto_loop(mosq, drop_slice_ms, 1) != MOSQ_ERR_SUCCESS)
                    break;
            }
        }

        Result<void> store_session_expiry()
        {
            PropertyList list;
            auto added = check(
                mosquitto_property_add_int32(list.out(), MQTT_PROP_SESSION_EXPIRY_INTERVAL, session_expiry_seconds),
                "mqtt session expiry");
            SIHD_UNEXPECTED_RETURN(added);
            // only this call takes CONNECT properties: it keeps them, then refuses the null host before any socket
            const int rc = mosquitto_connect_bind_v5(mosq, nullptr, 0, keepalive_seconds, nullptr, list.get());
            if (rc != MOSQ_ERR_INVAL)
                return err(io_error, fmt::format("mqtt session expiry: not stored: {}", mosquitto_strerror(rc)));
            return {};
        }

        Result<void> store_tls_context()
        {
            auto stored = check(mosquitto_void_option(mosq, MOSQ_OPT_SSL_CTX, tls_context.native()), "mqtt tls");
            SIHD_UNEXPECTED_RETURN(stored);
            // the context is complete: nothing of libmosquitto is loaded over it
            auto complete = check(mosquitto_int_option(mosq, MOSQ_OPT_SSL_CTX_WITH_DEFAULTS, 0), "mqtt tls");
            SIHD_UNEXPECTED_RETURN(complete);
            // loads no CA without the defaults, but libmosquitto skips the name of the broker without it
            return check(mosquitto_int_option(mosq, MOSQ_OPT_TLS_USE_OS_CERTS, 1), "mqtt tls");
        }

        Result<void> create_handle()
        {
            auto inited = global_init();
            SIHD_UNEXPECTED_RETURN(inited);

            mosq = mosquitto_new(or_null(client_id), session_expiry_seconds == 0, this);
            if (mosq == nullptr)
                return std::unexpected(Error::from_errno("mosquitto_new"));

            // without it a publish from another thread writes the socket itself, against the loop
            auto threaded = check(mosquitto_threaded_set(mosq, true), "mosquitto_threaded_set");
            SIHD_UNEXPECTED_RETURN(threaded);

            const int version = protocol == Protocol::v5 ? MQTT_PROTOCOL_V5 : MQTT_PROTOCOL_V311;
            auto versioned = check(mosquitto_int_option(mosq, MOSQ_OPT_PROTOCOL_VERSION, version), "mqtt protocol");
            SIHD_UNEXPECTED_RETURN(versioned);

            if (session_expiry_seconds != 0)
            {
                auto stored = this->store_session_expiry();
                SIHD_UNEXPECTED_RETURN(stored);
            }

            if (!username.empty())
            {
                auto set = check(mosquitto_username_pw_set(mosq, username.c_str(), or_null(password)),
                                 "mqtt credentials");
                SIHD_UNEXPECTED_RETURN(set);
            }
            if (tls_context)
            {
                auto set = this->store_tls_context();
                SIHD_UNEXPECTED_RETURN(set);
            }
            if (will)
            {
                auto set = check(mosquitto_will_set(mosq,
                                                    will->topic.c_str(),
                                                    static_cast<int>(will->payload.size()),
                                                    will->payload.data(),
                                                    static_cast<int>(will->qos),
                                                    will->retain),
                                 "mqtt will");
                SIHD_UNEXPECTED_RETURN(set);
            }

            mosquitto_connect_v5_callback_set(mosq, &Impl::connect_callback);
            mosquitto_disconnect_callback_set(mosq, &Impl::disconnect_callback);
            mosquitto_message_v5_callback_set(mosq, &Impl::message_callback);
            mosquitto_subscribe_callback_set(mosq, &Impl::subscribe_callback);
            return {};
        }

        // an exception must not unwind through libmosquitto: loop() rethrows it
        template <typename Function>
        void guarded(Function && function)
        {
            try
            {
                function();
            }
            catch (...)
            {
                if (!exception)
                    exception = std::current_exception();
            }
        }

        static void
            connect_callback(mosquitto *, void *object, int code, int flags, const mosquitto_property *properties)
        {
            auto *impl = static_cast<Impl *>(object);
            impl->guarded([&] {
                if (code != 0)
                {
                    impl->refused_code = code;
                    return;
                }
                // absent from a 3.1.1 CONNACK and from a v5 one which does not restrict it
                uint8_t retain = 1;
                mosquitto_property_read_byte(properties, MQTT_PROP_RETAIN_AVAILABLE, &retain, false);
                uint32_t packet_size = 0;
                mosquitto_property_read_int32(properties, MQTT_PROP_MAXIMUM_PACKET_SIZE, &packet_size, false);

                {
                    std::lock_guard lock(impl->mutex);
                    impl->accepted = true;
                    impl->connected = true;
                    // bit 0 of the CONNACK acknowledge flags: session present
                    impl->session_present = (flags & 0x01) != 0;
                    impl->retain_available = retain != 0;
                    impl->maximum_packet_size = packet_size;
                }

                impl->handler.on_connect();
            });
            // libmosquitto reads errno after the callbacks
            errno = 0;
        }

        // called twice on a v5 server DISCONNECT when messages are unacknowledged
        static void disconnect_callback(mosquitto *, void *object, int code)
        {
            auto *impl = static_cast<Impl *>(object);
            // here errno still holds the cause of the loss, which loop() reports
            const int cause = errno;
            if (!impl->disconnect_code)
            {
                impl->disconnect_code = code;
                // sampled before on_disconnect(), which may call disconnect()
                std::lock_guard lock(impl->mutex);
                impl->closing_at_disconnect = impl->closing;
            }

            impl->guarded([&] {
                bool was_connected = false;
                {
                    std::lock_guard lock(impl->mutex);
                    was_connected = impl->connected;
                    impl->forget_connection();
                }
                if (was_connected)
                    impl->handler.on_disconnect();
            });
            errno = cause;
        }

        static void message_callback(mosquitto *,
                                     void *object,
                                     const mosquitto_message *native,
                                     const mosquitto_property *properties)
        {
            auto *impl = static_cast<Impl *>(object);
            impl->guarded([&] {
                const Message message {
                    .topic = native->topic,
                    .payload = ArrByteView(native->payload, static_cast<size_t>(native->payloadlen)),
                    .qos = static_cast<Qos>(native->qos),
                    .retain = native->retain,
                    .properties = read_properties(properties),
                };
                impl->handler.on_message(message);
            });
            errno = 0;
        }

        static void subscribe_callback(mosquitto *, void *object, int message_id, int count, const int *granted)
        {
            auto *impl = static_cast<Impl *>(object);
            impl->guarded([&] {
                std::string filter;
                {
                    std::lock_guard lock(impl->mutex);
                    auto node = impl->pending_subscriptions.extract(message_id);
                    if (node.empty())
                        return;
                    filter = std::move(node.mapped());
                }
                Result<void> result;
                const bool refused = count < 1 || granted[0] >= first_error_code;
                if (refused && impl->protocol == Protocol::v5 && count > 0)
                    result = err(reason_error(granted[0], io_error),
                                 fmt::format("mqtt subscription to '{}' refused: {}",
                                             filter,
                                             mosquitto_reason_string(granted[0])));
                else if (refused)
                    result = err(permission_denied, fmt::format("mqtt subscription to '{}' refused", filter));
                impl->handler.on_subscribe(filter, result);
            });
            errno = 0;
        }
};

MqttClient::MqttClient(const std::string & client_id, AMqttHandler & handler):
    _impl(std::make_unique<Impl>(client_id, handler))
{
}

MqttClient::~MqttClient()
{
    _impl->destroy_handle();
}

bool MqttClient::set_credentials(const std::string & username, const std::string & password)
{
    _impl->refuse_with_handle();
    if (username.empty())
        return false;
    _impl->username = username;
    _impl->password = password;
    return true;
}

bool MqttClient::set_tls_context(sihd::crypto::TlsContext ctx)
{
    _impl->refuse_with_handle();
    if (!ctx)
        return false;
    _impl->tls_context = std::move(ctx);
    return true;
}

bool MqttClient::set_will(const std::string & topic, ArrByteView payload, Qos qos, bool retain)
{
    _impl->refuse_with_handle();
    if (mosquitto_pub_topic_check(topic.c_str()) != MOSQ_ERR_SUCCESS || topic.empty()
        || payload.byte_size() > max_payload_size)
        return false;
    _impl->will = Will {topic, payload.cpp_str(), qos, retain};
    return true;
}

bool MqttClient::set_keepalive(Duration keepalive)
{
    _impl->refuse_with_handle();
    if (keepalive < Duration(time::sec(5)) || keepalive > Duration(time::sec(65535)))
        return false;
    _impl->keepalive_seconds = keepalive.seconds_int();
    return true;
}

bool MqttClient::set_protocol(Protocol protocol)
{
    _impl->refuse_with_handle();
    if (protocol != Protocol::v311 && protocol != Protocol::v5)
        return false;
    _impl->protocol = protocol;
    return true;
}

bool MqttClient::set_session_expiry(Duration expiry)
{
    _impl->refuse_with_handle();
    if (expiry < Duration(0))
        return false;
    const std::optional<uint32_t> seconds = expiry_seconds(expiry);
    // all 32 bits set means "never expires" in the protocol
    if (!seconds || *seconds == std::numeric_limits<uint32_t>::max())
        return false;
    _impl->session_expiry_seconds = *seconds;
    return true;
}

Result<void> MqttClient::connect(ZStringView host, int port)
{
    _impl->refuse_in_hook();
    // checked first: libmosquitto refuses it too late, and takes 0 for a unix socket without verifying the TLS name
    if (port < 1 || port > 65535)
        return err(invalid_argument, fmt::format("mqtt connect: invalid port {}", port));
    if (_impl->session_expiry_seconds != 0)
    {
        if (_impl->protocol != Protocol::v5)
            return err(not_supported, "mqtt connect: a session expiry needs MQTT 5");
        if (_impl->client_id.empty())
            return err(invalid_argument, "mqtt connect: a session expiry needs a client id");
    }

    const bool created = _impl->mosq == nullptr;
    Result<void> started;
    {
        std::lock_guard lock(_impl->mutex);
        _impl->forget_connection();
        _impl->closing = false;
        _impl->dropped = false;
        _impl->accepted = false;
        if (created)
            started = _impl->create_handle();
        _impl->connecting = started.has_value();
    }

    if (started)
    {
        const sihd::sys::BrokenPipeGuard broken_pipe_guard;
        started = check(mosquitto_connect_async(_impl->mosq, host.c_str(), port, _impl->keepalive_seconds),
                        "mqtt connect");
    }

    bool abandoned = false;
    {
        std::lock_guard lock(_impl->mutex);
        abandoned = _impl->connecting && _impl->closing;
        _impl->connecting = false;
    }

    // only a handle made by this call holds no message
    if (created && (abandoned || !started))
        _impl->destroy_handle();
    else if (abandoned)
        _impl->drop_attempt();
    if (abandoned)
        return err(closed, "mqtt connect: disconnected while connecting");
    return started;
}

Result<void> MqttClient::loop(Duration timeout)
{
    _impl->refuse_in_hook();
    if (_impl->mosq == nullptr || _impl->dropped || mosquitto_socket(_impl->mosq) < 0)
        return err(closed, "mqtt loop: not connected");

    _impl->refused_code.reset();
    _impl->disconnect_code.reset();
    _impl->in_loop = true;
    int rc = MOSQ_ERR_SUCCESS;
    int errno_value = 0;
    {
        const sihd::sys::BrokenPipeGuard broken_pipe_guard;
        errno = 0;
        // max_packets only bounds the writes: the reads follow the number of unacknowledged messages
        rc = mosquitto_loop(_impl->mosq, std::max(0, timeout.milliseconds_int()), 1);
        errno_value = errno;
    }
    _impl->in_loop = false;

    {
        std::lock_guard lock(_impl->mutex);
        if (mosquitto_socket(_impl->mosq) < 0)
            _impl->forget_connection();
    }
    if (_impl->exception)
        std::rethrow_exception(std::exchange(_impl->exception, nullptr));
    if (_impl->refused_code)
        return std::unexpected(connack_error(_impl->protocol, *_impl->refused_code));
    // libmosquitto succeeds after a v5 server DISCONNECT, on a connection which is closed
    if (rc == MOSQ_ERR_SUCCESS && _impl->disconnect_code && !_impl->closing_at_disconnect)
        return err(reason_error(*_impl->disconnect_code, closed),
                   fmt::format("mqtt loop: server disconnected: {}", mosquitto_reason_string(*_impl->disconnect_code)));
    // a 3.1.1 broker answers a v5 CONNECT with a CONNACK without properties, malformed for libmosquitto
    if (rc == MOSQ_ERR_MALFORMED_PACKET && _impl->protocol == Protocol::v5 && !_impl->accepted)
        return err(not_supported, "mqtt connect: malformed CONNACK, the broker may not speak MQTT 5");

    errno = errno_value;
    return check(rc, "mqtt loop");
}

Result<void> MqttClient::disconnect()
{
    std::lock_guard lock(_impl->mutex);
    if (_impl->mosq == nullptr)
        return err(closed, "mqtt disconnect: not connected");
    _impl->closing = true;
    if (_impl->connecting)
        return {};
    return check(mosquitto_disconnect(_impl->mosq), "mqtt disconnect");
}

void MqttClient::close()
{
    _impl->refuse_in_hook();
    _impl->destroy_handle();
}

bool MqttClient::is_connected() const
{
    std::lock_guard lock(_impl->mutex);
    return _impl->connected;
}

bool MqttClient::session_resumed() const
{
    std::lock_guard lock(_impl->mutex);
    return _impl->session_present;
}

Result<void> MqttClient::publish(ZStringView topic, ArrByteView payload, Qos qos, bool retain)
{
    return this->publish(topic, payload, qos, retain, Properties {});
}

Result<void>
    MqttClient::publish(ZStringView topic, ArrByteView payload, Qos qos, bool retain, const Properties & properties)
{
    if (payload.byte_size() > max_payload_size)
        return err(overflow, fmt::format("mqtt publish: payload of {} bytes", payload.byte_size()));

    std::lock_guard lock(_impl->mutex);
    if (!_impl->can_send())
        return err(closed, "mqtt publish: not connected");
    if (retain && !_impl->retain_available)
        return err(not_supported, "mqtt publish: the broker does not retain messages");
    if (_impl->protocol != Protocol::v5 && properties != Properties {})
        return err(not_supported, "mqtt publish: properties need MQTT 5");

    PropertyList list;
    auto filled = fill_properties(list, properties);
    SIHD_UNEXPECTED_RETURN(filled);

    const size_t packet_size = publish_packet_size(std::string_view(topic.c_str()).size(),
                                                   payload.byte_size(),
                                                   qos,
                                                   properties);
    if (_impl->maximum_packet_size != 0 && packet_size > _impl->maximum_packet_size)
        return err(overflow, fmt::format("mqtt publish: packet of {} bytes over the broker maximum", packet_size));

    const int rc = mosquitto_publish_v5(_impl->mosq,
                                        nullptr,
                                        topic.c_str(),
                                        static_cast<int>(payload.byte_size()),
                                        payload.buf(),
                                        static_cast<int>(qos),
                                        retain,
                                        list.get());
    // the link dropped since the check: libmosquitto keeps the message and sends it on the next connection
    if (rc == MOSQ_ERR_NO_CONN && qos != Qos::at_most_once)
        return {};
    return check(rc, "mqtt publish");
}

Result<void> MqttClient::subscribe(ZStringView filter, Qos qos)
{
    // held across the call: the SUBACK must not be handled before the insertion
    std::lock_guard lock(_impl->mutex);
    if (!_impl->can_send())
        return err(closed, "mqtt subscribe: not connected");
    int message_id = 0;
    const int rc = mosquitto_subscribe(_impl->mosq, &message_id, filter.c_str(), static_cast<int>(qos));
    if (rc == MOSQ_ERR_SUCCESS)
        _impl->pending_subscriptions.insert_or_assign(message_id, std::string(filter.c_str()));
    return check(rc, "mqtt subscribe");
}

Result<void> MqttClient::unsubscribe(ZStringView filter)
{
    std::lock_guard lock(_impl->mutex);
    if (!_impl->can_send())
        return err(closed, "mqtt unsubscribe: not connected");
    return check(mosquitto_unsubscribe(_impl->mosq, nullptr, filter.c_str()), "mqtt unsubscribe");
}

} // namespace sihd::mqtt
