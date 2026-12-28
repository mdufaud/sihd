#ifndef __SIHD_MQTT_MQTTCLIENT_HPP__
#define __SIHD_MQTT_MQTTCLIENT_HPP__

#include <memory>
#include <string>

#include <sihd/crypto/TlsContext.hpp>
#include <sihd/mqtt/AMqttHandler.hpp>
#include <sihd/mqtt/Message.hpp>
#include <sihd/mqtt/Properties.hpp>
#include <sihd/util/ArrayView.hpp>
#include <sihd/util/Duration.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/ZStringView.hpp>

namespace sihd::mqtt
{

enum class Protocol
{
    v311,
    v5
};

// connect(), loop(), close() on one owner thread and never in a hook, the other calls from any thread
class MqttClient
{
    public:
        // handler outlives the client
        MqttClient(const std::string & client_id, AMqttHandler & handler);
        ~MqttClient();

        MqttClient(const MqttClient &) = delete;
        MqttClient & operator=(const MqttClient &) = delete;

        // setters throw std::logic_error between a successful connect() and close()
        bool set_credentials(const std::string & username, const std::string & password);
        // verifies the certificate and the name of the broker, unless the context turned set_verify_peer() off
        bool set_tls_context(sihd::crypto::TlsContext ctx);
        bool set_will(const std::string & topic,
                      sihd::util::ArrByteView payload,
                      Qos qos = Qos::at_most_once,
                      bool retain = false);
        bool set_keepalive(sihd::util::Duration keepalive);
        // v311 by default, no fallback to it when a broker refuses v5
        bool set_protocol(Protocol protocol);
        // v5 only, 0 (default): clean start and no session, else the broker keeps it this long after a loss
        bool set_session_expiry(sihd::util::Duration expiry);

        // starts an attempt (resolution blocks), dropping any open or pending connection without on_disconnect()
        sihd::util::Result<void> connect(sihd::util::ZStringView host, int port);
        sihd::util::Result<void> loop(sihd::util::Duration timeout);
        sihd::util::Result<void> disconnect();
        // drops the unacknowledged messages, calls no hook
        void close();
        bool is_connected() const;
        // the last accepted CONNACK said session present
        bool session_resumed() const;

        // QoS 0 success means queued, not sent
        sihd::util::Result<void> publish(sihd::util::ZStringView topic,
                                         sihd::util::ArrByteView payload,
                                         Qos qos = Qos::at_most_once,
                                         bool retain = false);
        // non empty properties need v5: not_supported in 3.1.1
        sihd::util::Result<void> publish(sihd::util::ZStringView topic,
                                         sihd::util::ArrByteView payload,
                                         Qos qos,
                                         bool retain,
                                         const Properties & properties);
        sihd::util::Result<void> subscribe(sihd::util::ZStringView filter, Qos qos = Qos::at_most_once);
        sihd::util::Result<void> unsubscribe(sihd::util::ZStringView filter);

    private:
        struct Impl;

        std::unique_ptr<Impl> _impl;
};

} // namespace sihd::mqtt

#endif
