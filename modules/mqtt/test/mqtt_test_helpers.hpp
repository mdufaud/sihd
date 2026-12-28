#ifndef __SIHD_MQTT_TEST_HELPERS_HPP__
#define __SIHD_MQTT_TEST_HELPERS_HPP__

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include <sihd/crypto/Certificate.hpp>
#include <sihd/crypto/PrivateKey.hpp>
#include <sihd/crypto/TlsContext.hpp>
#include <sihd/mqtt/MqttClient.hpp>
#include <sihd/net/INetServerHandler.hpp>
#include <sihd/net/Socket.hpp>
#include <sihd/net/TcpServer.hpp>
#include <sihd/net/TlsConnection.hpp>
#include <sihd/util/ALogger.hpp>
#include <sihd/util/Waitable.hpp>
#include <sihd/util/Worker.hpp>

namespace test
{

enum class BrokerEvent
{
    connect,
    subscribe,
    unsubscribe,
    publish,
    // QoS 2 acknowledgements of the client
    pubrec,
    pubcomp,
    disconnect,
    closed
};

struct BrokerConnect
{
        std::string client_id;
        std::string username;
        std::string password;
        std::string will_topic;
        std::string will_payload;
        bool will_retain = false;
        uint16_t keepalive = 0;
        // 4 for 3.1.1, 5 for v5
        uint8_t level = 0;
        // bit 1 of the CONNECT flags: clean session in 3.1.1, clean start in v5
        bool clean_start = false;
        // v5 property, in seconds, none when not sent
        std::optional<uint32_t> session_expiry = {};
};

struct BrokerPublish
{
        std::string topic;
        std::string payload;
        int qos = 0;
        bool retain = false;
        // decoded by the broker from a v5 PUBLISH
        sihd::mqtt::Properties properties = {};

        bool operator==(const BrokerPublish &) const = default;
};

// names the two instances of a test parameterized by the protocol
inline std::string protocol_name(const ::testing::TestParamInfo<sihd::mqtt::Protocol> & info)
{
    return info.param == sihd::mqtt::Protocol::v5 ? "v5" : "v311";
}

// self signed, for localhost by default, saved at path
bool make_certificate(sihd::crypto::Certificate & certificate,
                      sihd::crypto::PrivateKey & key,
                      const std::string & path,
                      const std::vector<std::string> & alt_names = {"IP:127.0.0.1", "DNS:localhost"});

// keeps the messages of every logger
class MessageLog: public sihd::util::ALogger
{
    public:
        MessageLog(): ALogger("message-log") {}

        void log(const sihd::util::LogInfo & info, std::string_view msg) override;

        bool contains(const std::string & message);
        // one blocking wait, signaled by the logging thread
        bool wait(const std::string & message);

    private:
        sihd::util::Waitable _waitable;
        std::vector<std::string> _messages;
};

// MQTT 3.1.1 and v5 broker for one client at a time, on a free loopback port
class FakeBroker: public sihd::net::INetServerHandler
{
    public:
        FakeBroker();
        ~FakeBroker();

        // nothing below changes once the client connects, but the refused filters
        void set_tls_context(const sihd::crypto::TlsContext & context);
        void refuse_connect(uint8_t code);
        // the reason code is the v5 SUBACK one, a 3.1.1 client always gets 0x80
        void refuse_filter(const std::string & filter, uint8_t reason_code = 0x87);
        // the first QoS 1 publications are received but never acknowledged
        void withhold_pubacks(size_t count = 1);
        // v5 only: restrictions of the CONNACK, reason code of the PUBACKs
        void set_maximum_qos(uint8_t qos);
        void refuse_retain();
        void set_maximum_packet_size(uint32_t size);
        void set_receive_maximum(uint16_t count);
        void refuse_publications(uint8_t reason_code);
        // answers a v5 CONNECT as a broker knowing 3.1.1 only
        void speak_311_only();
        // a PINGRESP with reserved flags set, sent in the same write as the CONNACK
        void follow_connack_with_malformed_packet();
        // v5: a client asking for a session expiry gets its subscriptions back on its next connection
        void keep_sessions();
        bool start();
        int port() const;

        // next connections are accepted and never get a CONNACK
        void stay_silent();
        // next connections get their CONNACK again
        void answer_again();
        // QoS 0 message to the client, sent by the server thread whatever it subscribed to
        void publish(const std::string & topic, const std::string & payload);
        // QoS 2 message to the client, then its PUBREL: both sent by the server thread when asked
        void
            publish_qos2(const std::string & topic, const std::string & payload, uint16_t message_id, bool dup = false);
        void release(uint16_t message_id);
        // QoS 1 message kept by every session whose client is away and subscribed to this exact topic,
        // sent right after its next CONNACK, in the same write; returns the number of those sessions
        size_t publish_to_sessions(const std::string & topic, const std::string & payload);
        // drops every kept session
        void forget_sessions();
        void cut_client();
        // v5 DISCONNECT sent by the server thread, the connection is left to the client to close
        void disconnect_client(uint8_t reason_code);
        // abortive close: the client gets an RST
        void reset_client();

        size_t count(BrokerEvent event);
        // one blocking wait, signaled by the server thread
        bool wait(BrokerEvent event, size_t expected_count);

        std::vector<BrokerConnect> connects();
        std::vector<std::string> subscriptions();
        std::vector<std::string> unsubscriptions();
        std::vector<BrokerPublish> publications();

    protected:
        void handle_no_activity(sihd::net::INetServer *server, sihd::util::time::UnixTime milliseconds) override;
        void handle_activity(sihd::net::INetServer *server, sihd::util::time::UnixTime milliseconds) override;
        void handle_new_client(sihd::net::INetServer *server) override;
        void handle_client_read(sihd::net::INetServer *server, int socket) override;
        void handle_client_write(sihd::net::INetServer *server, int socket) override;
        void handle_after_activity(sihd::net::INetServer *server) override;

    private:
        struct Session
        {
                std::map<std::string, int> granted;
                std::vector<BrokerPublish> kept;
        };

        // a PUBREL when there is no publication
        struct Qos2Send
        {
                std::optional<BrokerPublish> publication;
                uint16_t message_id = 0;
                bool dup = false;
        };

        // true when a kept session is taken back
        bool _open_session(const BrokerConnect & connect);
        // the PUBLISH packets the taken session kept
        std::string _kept_packets();
        bool _read();
        void _drop(sihd::net::INetServer *server);
        void _consume_packets();
        void _handle_packet(uint8_t header, std::string_view body);
        void _on_connect(std::string_view body);
        void _on_subscribe(std::string_view body);
        void _on_unsubscribe(std::string_view body);
        void _on_publish(uint8_t header, std::string_view body);
        void _send_qos2(const Qos2Send & send);
        static std::string _packet(uint8_t header, std::string_view body);
        void _send(uint8_t header, std::string_view body, std::string_view trailing = "");
        void _signal(BrokerEvent event);

        sihd::net::TcpServer _server;
        sihd::util::Worker _worker;
        int _port = 0;

        std::optional<sihd::crypto::TlsContext> _tls_context;
        uint8_t _connack_code = 0;
        std::map<std::string, uint8_t> _refused_filters;
        std::atomic<bool> _silent = false;
        size_t _withheld_pubacks = 0;
        // CONNACK properties of a v5 client, encoded
        std::string _properties;
        uint8_t _puback_code = 0;
        bool _only_311 = false;
        std::string _after_connack;
        bool _keep_sessions = false;
        // of the current client
        uint8_t _level = 0;
        std::optional<uint8_t> _disconnect_code;

        // server thread only, but the socket shutdown of cut_client()
        std::mutex _client_mutex;
        std::unique_ptr<sihd::net::Socket> _client;
        std::unique_ptr<sihd::net::TlsConnection> _tls;
        std::string _buffer;
        std::map<std::string, int> _granted;
        uint16_t _next_message_id = 0;
        // message ids of the forwarded QoS 2 messages, released on their PUBREC
        std::set<uint16_t> _forwarded_qos2;
        bool _drop_requested = false;
        std::atomic<bool> _reset_requested = false;

        // records, under the waitable's guard
        sihd::util::Waitable _waitable;
        std::vector<BrokerPublish> _outgoing;
        std::vector<Qos2Send> _outgoing_qos2;
        std::map<std::string, Session> _sessions;
        // client id of the connected client whose session is kept
        std::string _session_id;
        std::map<BrokerEvent, size_t> _counts;
        std::vector<BrokerConnect> _connects;
        std::vector<std::string> _subscriptions;
        std::vector<std::string> _unsubscriptions;
        std::vector<BrokerPublish> _publications;
};

} // namespace test

#endif
