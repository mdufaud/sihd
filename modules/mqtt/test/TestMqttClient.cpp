#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <functional>
#include <semaphore>
#include <stdexcept>

#include <gtest/gtest.h>

#include <sihd/crypto/Certificate.hpp>
#include <sihd/crypto/PrivateKey.hpp>
#include <sihd/crypto/TlsContext.hpp>
#include <sihd/mqtt/MqttClient.hpp>
#include <sihd/net/IpAddr.hpp>
#include <sihd/net/Socket.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Synchronizer.hpp>
#include <sihd/util/Worker.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/time.hpp>

#include "../../net/test/net_test_helpers.hpp"
#include "mqtt_test_helpers.hpp"

#if defined(__GLIBC__) && !defined(SIHD_STATIC)
# include <dlfcn.h>
# include <netdb.h>
#endif

namespace
{
std::binary_semaphore resolver_entered {0};
std::binary_semaphore resolver_release {0};
} // namespace

#if defined(__GLIBC__) && !defined(SIHD_STATIC)
// interposes the resolution done by libmosquitto: "slow.test" holds connect() in the resolver
extern "C" int
    getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **results)
{
    static const auto real = reinterpret_cast<decltype(&getaddrinfo)>(dlsym(RTLD_NEXT, "getaddrinfo"));
    if (node != nullptr && std::string_view(node) == "slow.test")
    {
        resolver_entered.release();
        (void)resolver_release.try_acquire_for(std::chrono::seconds(5));
        node = "127.0.0.1";
    }
    return real(node, service, hints, results);
}

namespace
{
constexpr bool has_slow_resolver = true;
}
#else
namespace
{
constexpr bool has_slow_resolver = false;
}
#endif

namespace test
{
using namespace sihd::util;
using namespace sihd::mqtt;
using namespace sihd::crypto;
using sihd::net::IpAddr;
using sihd::net::Socket;
using sihd::sys::TmpDir;
namespace fs = sihd::sys::fs;
using enum sihd::util::ErrorCode;
using namespace std::string_view_literals;

namespace
{

constexpr auto pump_bound = std::chrono::seconds(5);
constexpr Duration loop_timeout(time::milli(20));
// the number of pending messages the client announces it accepts, by default
constexpr uint16_t receive_maximum = 20;

struct Received
{
        std::string topic;
        std::string payload;
        Qos qos;
        bool retain;
        Properties properties = {};

        bool operator==(const Received &) const = default;
};

struct Subscribed
{
        std::string filter;
        ErrorCode code;
        std::string message;

        bool operator==(const Subscribed &) const = default;
};

struct Refusal
{
        uint8_t connack_code;
        ErrorCode expected;
};

struct PacketLimit
{
        uint32_t packet_size;
        size_t content_type_qos0;
        size_t content_type_qos1;
};

class RecordingHandler: public AMqttHandler
{
    public:
        void on_connect() override
        {
            ++connections;
            if (when_connected)
                when_connected();
        }

        void on_disconnect() override
        {
            ++disconnections;
            if (when_disconnected)
                when_disconnected();
        }

        void on_message(const sihd::mqtt::Message & message) override
        {
            messages.push_back({std::string(message.topic),
                                message.payload.cpp_str(),
                                message.qos,
                                message.retain,
                                message.properties});
            if (when_message)
                when_message();
        }

        void on_subscribe(std::string_view filter, const Result<void> & result) override
        {
            subscriptions.push_back(
                {std::string(filter), result ? none : result.error().code, result ? "" : result.error().message});
        }

        std::function<void()> when_connected;
        std::function<void()> when_message;
        std::function<void()> when_disconnected;
        int connections = 0;
        int disconnections = 0;
        std::vector<Received> messages;
        std::vector<Subscribed> subscriptions;
};

// loops the client in the test thread until the condition, an error of loop() or the bound
Result<void> pump(MqttClient & client, const std::function<bool()> & done)
{
    const auto deadline = std::chrono::steady_clock::now() + pump_bound;
    while (!done())
    {
        if (std::chrono::steady_clock::now() > deadline)
            return std::unexpected(Error(timeout, "test deadline"));
        auto looped = client.loop(loop_timeout);
        SIHD_UNEXPECTED_RETURN(looped);
    }
    return {};
}

Result<void> pump_until_error(MqttClient & client)
{
    return pump(client, [] { return false; });
}

ErrorCode code_of(const Result<void> & result)
{
    return result ? none : result.error().code;
}

Properties every_property()
{
    Properties properties;
    properties.message_expiry = Duration(time::sec(30));
    properties.response_topic = "replies/sensor";
    // binary: a NUL and bytes which are not UTF-8
    properties.correlation_data = {0x00, 0x2A, 0xFF, 0x80};
    properties.content_type = "application/json";
    // a repeated name and an empty value, both legal
    properties.user_properties = {{"unit", "celsius"}, {"tag", "first"}, {"tag", ""}, {"tag", "last"}};
    return properties;
}

} // namespace

class TestMqttClient: public ::testing::Test
{
    protected:
        TestMqttClient() { LoggerManager::stream(); }

        virtual ~TestMqttClient() { LoggerManager::clear_loggers(); }

        void use(Protocol protocol)
        {
            ASSERT_TRUE(_client.set_protocol(protocol));
            _protocol = protocol;
        }

        void start_broker() { ASSERT_TRUE(_broker.start()); }

        void connect_client() { this->connect_client(_broker); }

        void connect_client(FakeBroker & broker)
        {
            ASSERT_TRUE(_client.connect("127.0.0.1", broker.port()));
            ASSERT_TRUE(pump(_client, [this] { return _client.is_connected(); }));
        }

        void subscribe(const std::string & filter, Qos qos = Qos::at_most_once)
        {
            const size_t answered = _handler.subscriptions.size();

            ASSERT_TRUE(_client.subscribe(filter, qos));
            ASSERT_TRUE(pump(_client, [&] { return _handler.subscriptions.size() > answered; }));
        }

        void roundtrip(Qos qos)
        {
            ASSERT_NO_FATAL_FAILURE(this->start_broker());
            ASSERT_NO_FATAL_FAILURE(this->connect_client());
            ASSERT_NO_FATAL_FAILURE(this->subscribe("sensors/one", qos));

            ASSERT_TRUE(_client.publish("sensors/one", "first"sv, qos));
            ASSERT_TRUE(_client.publish("sensors/one", ""sv, qos));
            ASSERT_TRUE(pump(_client, [this] { return _handler.messages.size() == 2; }));

            const std::vector<Received> expected_messages {{"sensors/one", "first", qos, false},
                                                           {"sensors/one", "", qos, false}};
            EXPECT_EQ(_handler.messages, expected_messages);

            const std::vector<BrokerPublish> expected_publications {
                {"sensors/one", "first", static_cast<int>(qos), false},
                {"sensors/one", "", static_cast<int>(qos), false}};
            EXPECT_EQ(_broker.publications(), expected_publications);
        }

        // QoS 2 messages of the broker on the ids 1 to count, until the client has acknowledged them all
        void receive_qos2(FakeBroker & broker, const std::string & payload, uint16_t count, bool dup = false)
        {
            const size_t received = broker.count(BrokerEvent::pubrec);

            for (uint16_t id = 1; id <= count; ++id)
                broker.publish_qos2("sensors/one", payload, id, dup);
            ASSERT_TRUE(pump(_client, [&] { return broker.count(BrokerEvent::pubrec) == received + count; }));
        }

        void release_qos2(uint16_t count)
        {
            const size_t completed = _broker.count(BrokerEvent::pubcomp);

            for (uint16_t id = 1; id <= count; ++id)
                _broker.release(id);
            ASSERT_TRUE(pump(_client, [&] { return _broker.count(BrokerEvent::pubcomp) == completed + count; }));
        }

        void cut_and_reconnect()
        {
            const size_t closings = _broker.count(BrokerEvent::closed);

            _broker.cut_client();
            ASSERT_EQ(code_of(pump_until_error(_client)), closed);
            ASSERT_TRUE(_broker.wait(BrokerEvent::closed, closings + 1));
            ASSERT_NO_FATAL_FAILURE(this->connect_client());
        }

        void keep_session()
        {
            _broker.keep_sessions();
            ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
            ASSERT_TRUE(_client.set_session_expiry(Duration(time::sec(60))));
            ASSERT_NO_FATAL_FAILURE(this->start_broker());
            ASSERT_NO_FATAL_FAILURE(this->connect_client());
        }

        std::string tmp_path(std::string_view name) const { return fs::combine(_tmp_dir.path(), name); }

        void start_tls_broker()
        {
            Certificate certificate;
            PrivateKey key;
            ASSERT_TRUE(make_certificate(certificate, key, this->tmp_path("broker.pem")));
            ASSERT_NO_FATAL_FAILURE(this->start_tls_broker(certificate, key));
        }

        // client_ca: the broker requires a client certificate signed by it
        void start_tls_broker(const Certificate & certificate,
                              const PrivateKey & key,
                              const std::string & client_ca = "")
        {
            TlsContext context;
            ASSERT_TRUE(context.init(true));
            ASSERT_TRUE(context.set_certificate(certificate));
            ASSERT_TRUE(context.set_private_key(key));
            if (!client_ca.empty())
            {
                ASSERT_TRUE(context.load_ca_cert(client_ca));
                ASSERT_TRUE(context.set_verify_peer(true));
            }

            _broker.set_tls_context(context);
            ASSERT_NO_FATAL_FAILURE(this->start_broker());
        }

        // the client trusts the certificate saved under this name
        void use_tls(std::string_view ca_name)
        {
            TlsContext context;
            ASSERT_TRUE(context.init(false));
            ASSERT_TRUE(context.load_ca_cert(this->tmp_path(ca_name)));
            ASSERT_TRUE(_client.set_tls_context(context));
        }

        void connect_tls_then_reset()
        {
            ASSERT_NO_FATAL_FAILURE(this->start_tls_broker());
            ASSERT_NO_FATAL_FAILURE(this->use_tls("broker.pem"));
            ASSERT_NO_FATAL_FAILURE(this->connect_client());
#if !defined(__SIHD_WINDOWS__)
            // a write on the reset link must not rely on the process ignoring SIGPIPE
            _default_sigpipe.emplace(SIGPIPE, SIG_DFL);
            ASSERT_TRUE(_default_sigpipe->installed());
#endif
            _broker.reset_client();
            ASSERT_TRUE(_broker.wait(BrokerEvent::closed, 1));
        }

#if !defined(__SIHD_WINDOWS__)
        std::optional<ScopedSignalAction> _default_sigpipe;
#endif
        Protocol _protocol = Protocol::v311;
        TmpDir _tmp_dir;
        FakeBroker _broker;
        RecordingHandler _handler;
        MqttClient _client {"test-client", _handler};
};

class TestMqttClientBothVersions: public TestMqttClient,
                                  public ::testing::WithParamInterface<Protocol>
{
    protected:
        void SetUp() override { ASSERT_NO_FATAL_FAILURE(this->use(GetParam())); }
};

TEST_P(TestMqttClientBothVersions, test_mqttclient_connect_disconnect)
{
    ASSERT_TRUE(_client.set_credentials("user", "secret"));
    ASSERT_TRUE(_client.set_will("clients/test", "gone"sv, Qos::at_least_once));
    ASSERT_TRUE(_client.set_keepalive(Duration(time::sec(30))));
    ASSERT_NO_FATAL_FAILURE(this->start_broker());

    EXPECT_FALSE(_client.is_connected());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_TRUE(_client.disconnect());
    ASSERT_TRUE(pump(_client, [this] { return _handler.disconnections == 1; }));
    ASSERT_TRUE(_broker.wait(BrokerEvent::closed, 1));

    EXPECT_FALSE(_client.is_connected());
    EXPECT_EQ(_handler.connections, 1);
    EXPECT_EQ(_broker.count(BrokerEvent::disconnect), 1u);
    EXPECT_EQ(code_of(_client.loop(loop_timeout)), closed);

    const std::vector<BrokerConnect> connects = _broker.connects();
    ASSERT_EQ(connects.size(), 1u);
    EXPECT_EQ(connects[0].client_id, "test-client");
    EXPECT_EQ(connects[0].username, "user");
    EXPECT_EQ(connects[0].password, "secret");
    EXPECT_EQ(connects[0].will_topic, "clients/test");
    EXPECT_EQ(connects[0].will_payload, "gone");
    EXPECT_EQ(connects[0].keepalive, 30);
    EXPECT_EQ(connects[0].level, _protocol == Protocol::v5 ? 5 : 4);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_connect_while_open)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    // a refused argument leaves the connection as it is
    for (const int port : {-1, 0, 65536})
        EXPECT_EQ(code_of(_client.connect("127.0.0.1", port)), invalid_argument) << port;
    EXPECT_TRUE(_client.is_connected());

    ASSERT_TRUE(_client.connect("127.0.0.1", _broker.port()));
    EXPECT_FALSE(_client.is_connected());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    EXPECT_TRUE(_broker.wait(BrokerEvent::closed, 1));
    EXPECT_EQ(_handler.connections, 2);
    EXPECT_EQ(_handler.disconnections, 0);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_connect_while_pending)
{
    _broker.stay_silent();
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_client.connect("127.0.0.1", _broker.port()));
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::connect) == 1; }));

    _broker.answer_again();
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    EXPECT_EQ(_broker.count(BrokerEvent::connect), 2u);
    EXPECT_EQ(_handler.connections, 1);
    EXPECT_EQ(_handler.disconnections, 0);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_roundtrip_qos0)
{
    this->roundtrip(Qos::at_most_once);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_roundtrip_qos1)
{
    this->roundtrip(Qos::at_least_once);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_roundtrip_qos2)
{
    this->roundtrip(Qos::exactly_once);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_qos2_pending_messages_of_a_lost_session)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_NO_FATAL_FAILURE(this->receive_qos2(_broker, "lost", receive_maximum));
    ASSERT_NO_FATAL_FAILURE(this->cut_and_reconnect());
    ASSERT_NO_FATAL_FAILURE(this->receive_qos2(_broker, "new", receive_maximum));
    ASSERT_NO_FATAL_FAILURE(this->release_qos2(receive_maximum));

    const std::vector<Received> expected(receive_maximum, {"sensors/one", "new", Qos::exactly_once, false});
    EXPECT_EQ(_handler.messages, expected);
}

TEST_F(TestMqttClient, test_mqttclient_v5_qos2_sent_again_in_a_resumed_session)
{
    ASSERT_NO_FATAL_FAILURE(this->keep_session());
    ASSERT_NO_FATAL_FAILURE(this->receive_qos2(_broker, "once", receive_maximum));
    ASSERT_NO_FATAL_FAILURE(this->cut_and_reconnect());
    ASSERT_TRUE(_client.session_resumed());
    ASSERT_NO_FATAL_FAILURE(this->receive_qos2(_broker, "once", receive_maximum, true));
    ASSERT_NO_FATAL_FAILURE(this->release_qos2(receive_maximum));
    // a second entry of an id would be delivered by a second PUBREL
    ASSERT_NO_FATAL_FAILURE(this->release_qos2(receive_maximum));

    const std::vector<Received> expected(receive_maximum, {"sensors/one", "once", Qos::exactly_once, false});
    EXPECT_EQ(_handler.messages, expected);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_calls_from_hooks)
{
    _handler.when_connected = [this] {
        EXPECT_TRUE(_client.subscribe("echo"));
        EXPECT_TRUE(_client.publish("echo", "from hook"sv));
        EXPECT_THROW((void)_client.loop(loop_timeout), std::logic_error);
        EXPECT_THROW(_client.close(), std::logic_error);
    };
    _handler.when_message = [this] {
        EXPECT_TRUE(_client.disconnect());
    };
    ASSERT_NO_FATAL_FAILURE(this->start_broker());

    ASSERT_TRUE(_client.connect("127.0.0.1", _broker.port()));
    ASSERT_TRUE(pump(_client, [this] { return _handler.disconnections == 1; }));

    const std::vector<Received> expected_messages {{"echo", "from hook", Qos::at_most_once, false}};
    EXPECT_EQ(_handler.messages, expected_messages);
    EXPECT_TRUE(_broker.wait(BrokerEvent::disconnect, 1));
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_unsubscribe)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_NO_FATAL_FAILURE(this->subscribe("dropped"));
    ASSERT_NO_FATAL_FAILURE(this->subscribe("kept"));

    ASSERT_TRUE(_client.unsubscribe("dropped"));
    ASSERT_TRUE(_client.publish("dropped", "lost"sv));
    ASSERT_TRUE(_client.publish("kept", "marker"sv));
    ASSERT_TRUE(pump(_client, [this] { return !_handler.messages.empty(); }));

    const std::vector<Received> expected_messages {{"kept", "marker", Qos::at_most_once, false}};
    EXPECT_EQ(_handler.messages, expected_messages);
    EXPECT_EQ(_broker.unsubscriptions(), std::vector<std::string> {"dropped"});
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_closed_port)
{
    // bound but not listening: the port stays ours and refuses
    Socket unlistened(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ASSERT_TRUE(unlistened.bind(IpAddr::localhost(0)));
    const int port = unlistened.local_port().value_or(0);
    ASSERT_GT(port, 0);

    Result<void> attempt = _client.connect("127.0.0.1", port);
    if (attempt)
        attempt = pump_until_error(_client);

    EXPECT_EQ(code_of(attempt), closed);
    EXPECT_EQ(_handler.connections, 0);
    EXPECT_EQ(_handler.disconnections, 0);
    EXPECT_EQ(code_of(_client.loop(loop_timeout)), closed);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_unreachable_address)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "libmosquitto leaves a winsock code in errno";

    // limited broadcast: the kernel refuses a TCP connect to it before any packet
    const Result<void> attempt = _client.connect("255.255.255.255", 1883);

    ASSERT_FALSE(attempt);
    EXPECT_EQ(attempt.error().code, error_errno(ENETUNREACH));
    EXPECT_EQ(attempt.error().message, std::string("mqtt connect: ") + std::strerror(ENETUNREACH));
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_refused_connack)
{
    // CONNACK return codes 1 to 5 of MQTT 3.1.1
    const std::vector<Refusal> refusals_311 {
        {{1, not_supported}, {2, invalid_argument}, {3, closed}, {4, permission_denied}, {5, permission_denied}}};
    // CONNACK reason codes of MQTT 5
    const std::vector<Refusal> refusals_v5 {{{0x80, io_error},          // unspecified error
                                             {0x84, not_supported},     // unsupported protocol version
                                             {0x85, invalid_argument},  // client identifier not valid
                                             {0x86, permission_denied}, // bad user name or password
                                             {0x87, permission_denied}, // not authorized
                                             {0x88, closed},            // server unavailable
                                             {0x89, closed},            // server busy
                                             {0x8A, permission_denied}, // banned
                                             {0x9F, io_error}}};        // connection rate exceeded

    for (const Refusal & refusal : _protocol == Protocol::v5 ? refusals_v5 : refusals_311)
    {
        FakeBroker broker;
        broker.refuse_connect(refusal.connack_code);
        ASSERT_TRUE(broker.start());

        ASSERT_TRUE(_client.connect("127.0.0.1", broker.port()));
        const Result<void> looped = pump_until_error(_client);

        EXPECT_EQ(code_of(looped), refusal.expected) << static_cast<int>(refusal.connack_code);
        if (refusal.connack_code == 0x87)
        {
            EXPECT_EQ(looped.error().message, "mqtt connect: Not authorized");
        }
        EXPECT_FALSE(_client.is_connected());
        _client.close();
    }

    EXPECT_EQ(_handler.connections, 0);
    EXPECT_EQ(_handler.disconnections, 0);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_refused_filter)
{
    _broker.refuse_filter("forbidden");
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    ASSERT_TRUE(_client.subscribe("forbidden"));
    ASSERT_TRUE(_client.subscribe("allowed", Qos::at_least_once));
    ASSERT_TRUE(pump(_client, [this] { return _handler.subscriptions.size() == 2; }));

    const std::vector<Subscribed> expected {
        {"forbidden",
         permission_denied,
         _protocol == Protocol::v5 ? "mqtt subscription to 'forbidden' refused: Not authorized"
                                   : "mqtt subscription to 'forbidden' refused"},
        {"allowed", none, ""}};
    EXPECT_EQ(_handler.subscriptions, expected);
    EXPECT_TRUE(_client.is_connected());
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_invalid_arguments)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    EXPECT_EQ(code_of(_client.publish("wild/#", "data"sv)), invalid_argument);
    EXPECT_EQ(code_of(_client.publish("", "data"sv)), invalid_argument);
    EXPECT_EQ(code_of(_client.subscribe("bad/#/filter")), invalid_argument);
    EXPECT_EQ(code_of(_client.unsubscribe("bad/#/filter")), invalid_argument);

    // one byte past the protocol maximum, refused before the bytes are read
    const char byte = 0;
    EXPECT_EQ(code_of(_client.publish("big", ArrByteView(static_cast<const void *>(&byte), 268435456))), overflow);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_publish_while_disconnected)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());

    EXPECT_EQ(code_of(_client.publish("topic", "never"sv, Qos::at_least_once)), closed);
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    _broker.cut_client();
    EXPECT_EQ(code_of(pump_until_error(_client)), closed);
    EXPECT_EQ(_handler.disconnections, 1);

    EXPECT_EQ(code_of(_client.publish("topic", "lost qos0"sv)), closed);
    EXPECT_EQ(code_of(_client.publish("topic", "lost qos1"sv, Qos::at_least_once)), closed);
    EXPECT_EQ(code_of(_client.subscribe("topic")), closed);
    EXPECT_EQ(code_of(_client.unsubscribe("topic")), closed);

    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_NO_FATAL_FAILURE(this->subscribe("topic"));
    ASSERT_TRUE(_client.publish("topic", "marker"sv));
    ASSERT_TRUE(pump(_client, [this] { return !_handler.messages.empty(); }));

    const std::vector<BrokerPublish> expected_publications {{"topic", "marker", 0, false}};
    EXPECT_EQ(_broker.publications(), expected_publications);
    EXPECT_EQ(_handler.connections, 2);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_unacknowledged_resent)
{
    const Properties properties = _protocol == Protocol::v5 ? every_property() : Properties {};
    _broker.withhold_pubacks();
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    ASSERT_TRUE(_client.publish("topic", "pending"sv, Qos::at_least_once, false, properties));
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::publish) == 1; }));

    _broker.cut_client();
    EXPECT_EQ(code_of(pump_until_error(_client)), closed);

    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::publish) == 2; }));

    const std::vector<BrokerPublish> expected_publications {{"topic", "pending", 1, false, properties},
                                                            {"topic", "pending", 1, false, properties}};
    EXPECT_EQ(_broker.publications(), expected_publications);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_publish_from_another_thread)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    Synchronizer connected(2);
    _handler.when_connected = [&] {
        (void)connected.sync(Duration(time::sec(5)));
    };
    ASSERT_TRUE(_client.connect("127.0.0.1", _broker.port()));

    std::atomic<bool> stop {false};
    Worker worker([&] {
        while (!stop && _client.loop(Duration(time::milli(100))))
        {
        }
        return true;
    });
    ASSERT_TRUE(worker.start_sync_worker("mqtt-loop"));

    const bool was_connected = connected.sync(Duration(time::sec(5)));
    const Result<void> published = _client.publish("thread", "hello"sv, Qos::at_least_once);
    const bool received = _broker.wait(BrokerEvent::publish, 1);
    stop = true;
    (void)_client.disconnect();
    worker.stop_worker();

    ASSERT_TRUE(was_connected);
    ASSERT_TRUE(published);
    ASSERT_TRUE(received);
    const std::vector<BrokerPublish> expected_publications {{"thread", "hello", 1, false}};
    EXPECT_EQ(_broker.publications(), expected_publications);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_calls_during_slow_resolution)
{
    if constexpr (!has_slow_resolver)
        GTEST_SKIP() << "the resolver cannot be interposed";
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    Result<void> attempt;
    Worker worker([&] {
        attempt = _client.connect("slow.test", _broker.port());
        return true;
    });
    ASSERT_TRUE(worker.start_worker("mqtt-connect"));
    const bool resolving = resolver_entered.try_acquire_for(std::chrono::seconds(5));

    const auto before = std::chrono::steady_clock::now();
    const Result<void> published = _client.publish("topic", "early"sv, Qos::at_least_once);
    const Result<void> subscribed = _client.subscribe("topic");
    const Result<void> unsubscribed = _client.unsubscribe("topic");
    const bool connected = _client.is_connected();
    const Result<void> disconnected = _client.disconnect();
    const auto elapsed = std::chrono::steady_clock::now() - before;

    resolver_release.release();
    worker.stop_worker();

    ASSERT_TRUE(resolving);
    EXPECT_LT(elapsed, std::chrono::seconds(2));
    EXPECT_EQ(code_of(published), closed);
    EXPECT_EQ(code_of(subscribed), closed);
    EXPECT_EQ(code_of(unsubscribed), closed);
    EXPECT_FALSE(connected);
    EXPECT_TRUE(disconnected);
    EXPECT_EQ(code_of(attempt), closed);
    EXPECT_EQ(code_of(_client.loop(loop_timeout)), closed);

    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    EXPECT_EQ(_broker.count(BrokerEvent::connect), 1u);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_disconnect_during_slow_reconnection)
{
    if constexpr (!has_slow_resolver)
        GTEST_SKIP() << "the resolver cannot be interposed";
    _broker.withhold_pubacks();
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_TRUE(_client.publish("topic", "pending"sv, Qos::at_least_once));
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::publish) == 1; }));
    _broker.cut_client();
    EXPECT_EQ(code_of(pump_until_error(_client)), closed);

    Result<void> attempt;
    Worker worker([&] {
        attempt = _client.connect("slow.test", _broker.port());
        return true;
    });
    ASSERT_TRUE(worker.start_worker("mqtt-connect"));
    const bool resolving = resolver_entered.try_acquire_for(std::chrono::seconds(5));
    const Result<void> disconnected = _client.disconnect();
    resolver_release.release();
    worker.stop_worker();

    ASSERT_TRUE(resolving);
    EXPECT_TRUE(disconnected);
    EXPECT_EQ(code_of(attempt), closed);
    EXPECT_FALSE(_client.is_connected());
    EXPECT_EQ(code_of(_client.loop(loop_timeout)), closed);
    EXPECT_EQ(code_of(_client.publish("topic", "refused"sv, Qos::at_least_once)), closed);
    EXPECT_THROW(_client.set_keepalive(Duration(time::sec(30))), std::logic_error);
    // the abandoned connection is closed, not left to the next connect()
    EXPECT_TRUE(_broker.wait(BrokerEvent::closed, 2));

    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::publish) == 2; }));
    const std::vector<BrokerPublish> expected_publications {{"topic", "pending", 1, false},
                                                            {"topic", "pending", 1, false}};
    EXPECT_EQ(_broker.publications(), expected_publications);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_retain)
{
    ASSERT_TRUE(_client.set_will("clients/test", "gone"sv, Qos::at_most_once, true));
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    ASSERT_TRUE(_client.publish("state", "kept"sv, Qos::at_most_once, true));
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::publish) == 1; }));

    const std::vector<BrokerPublish> expected_publications {{"state", "kept", 0, true}};
    EXPECT_EQ(_broker.publications(), expected_publications);
    const std::vector<BrokerConnect> connects = _broker.connects();
    ASSERT_EQ(connects.size(), 1u);
    EXPECT_TRUE(connects[0].will_retain);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_tls_client_certificate)
{
    Certificate broker_certificate;
    PrivateKey broker_key;
    ASSERT_TRUE(make_certificate(broker_certificate, broker_key, this->tmp_path("broker.pem")));
    Certificate certificate;
    PrivateKey key;
    ASSERT_TRUE(make_certificate(certificate, key, this->tmp_path("client.pem")));
    ASSERT_NO_FATAL_FAILURE(this->start_tls_broker(broker_certificate, broker_key, this->tmp_path("client.pem")));

    TlsContext context;
    ASSERT_TRUE(context.init(false));
    ASSERT_TRUE(context.load_ca_cert(this->tmp_path("broker.pem")));
    ASSERT_TRUE(context.set_certificate(certificate));
    ASSERT_TRUE(context.set_private_key(key));
    ASSERT_TRUE(_client.set_tls_context(context));

    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    EXPECT_EQ(_broker.count(BrokerEvent::connect), 1u);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_hook_exception)
{
    _handler.when_connected = [] {
        throw std::runtime_error("thrown by hook");
    };
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_client.connect("127.0.0.1", _broker.port()));

    EXPECT_THROW((void)pump_until_error(_client), std::runtime_error);

    EXPECT_TRUE(_client.is_connected());
    ASSERT_NO_FATAL_FAILURE(this->subscribe("after"));
}

TEST_F(TestMqttClient, test_mqttclient_v5_refused_by_a_311_broker)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    _broker.speak_311_only();
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_client.connect("127.0.0.1", _broker.port()));

    const Result<void> looped = pump_until_error(_client);

    EXPECT_EQ(code_of(looped), not_supported);
    EXPECT_EQ(looped.error().message, "mqtt connect: malformed CONNACK, the broker may not speak MQTT 5");
    EXPECT_EQ(_handler.connections, 0);
    // no fallback to 3.1.1
    EXPECT_EQ(code_of(_client.loop(loop_timeout)), closed);
    EXPECT_EQ(_broker.count(BrokerEvent::connect), 1u);
}

TEST_F(TestMqttClient, test_mqttclient_v5_refused_filter_codes)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    _broker.refuse_filter("unspecified", 0x80); // unspecified error
    _broker.refuse_filter("invalid", 0x8F);     // topic filter invalid
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    ASSERT_NO_FATAL_FAILURE(this->subscribe("unspecified"));
    ASSERT_NO_FATAL_FAILURE(this->subscribe("invalid"));

    const std::vector<Subscribed> expected {
        {"unspecified", io_error, "mqtt subscription to 'unspecified' refused: Unspecified error"},
        {"invalid", io_error, "mqtt subscription to 'invalid' refused: Topic Filter invalid"}};
    EXPECT_EQ(_handler.subscriptions, expected);
}

TEST_F(TestMqttClient, test_mqttclient_v5_server_disconnect)
{
    // DISCONNECT reason codes: normal, server shutting down, session taken over, not authorized
    const std::array<Refusal, 4> reasons {{{0x00, closed}, {0x8B, closed}, {0x8E, closed}, {0x87, permission_denied}}};
    const std::array<std::string, 4> messages {"mqtt loop: server disconnected: Success",
                                               "mqtt loop: server disconnected: Server shutting down",
                                               "mqtt loop: server disconnected: Session taken over",
                                               "mqtt loop: server disconnected: Not authorized"};
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    ASSERT_NO_FATAL_FAILURE(this->start_broker());

    for (size_t i = 0; i < reasons.size(); ++i)
    {
        ASSERT_NO_FATAL_FAILURE(this->connect_client());
        _broker.disconnect_client(reasons[i].connack_code);

        const Result<void> looped = pump_until_error(_client);

        EXPECT_EQ(code_of(looped), reasons[i].expected);
        EXPECT_EQ(looped ? "" : looped.error().message, messages[i]);
        EXPECT_EQ(_handler.disconnections, static_cast<int>(i) + 1);
        EXPECT_FALSE(_client.is_connected());
        EXPECT_EQ(code_of(_client.loop(loop_timeout)), closed);
    }
}

TEST_F(TestMqttClient, test_mqttclient_v5_server_disconnect_with_unacknowledged_messages)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    _broker.withhold_pubacks(2);
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_TRUE(_client.publish("topic", "first"sv, Qos::at_least_once));
    ASSERT_TRUE(_client.publish("topic", "second"sv, Qos::at_least_once));
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::publish) == 2; }));

    _broker.disconnect_client(0x8B); // server shutting down
    const Result<void> looped = pump_until_error(_client);

    EXPECT_EQ(looped ? "" : looped.error().message, "mqtt loop: server disconnected: Server shutting down");
    EXPECT_EQ(_handler.disconnections, 1);
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::publish) == 4; }));
}

TEST_F(TestMqttClient, test_mqttclient_v5_server_disconnect_before_connack)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    _broker.stay_silent();
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_client.connect("127.0.0.1", _broker.port()));
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::connect) == 1; }));

    _broker.disconnect_client(0x89); // server busy

    EXPECT_EQ(code_of(pump_until_error(_client)), closed);
    EXPECT_EQ(_handler.connections, 0);
    EXPECT_EQ(_handler.disconnections, 0);
}

TEST_F(TestMqttClient, test_mqttclient_v5_qos_and_retain_not_available)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    _broker.set_maximum_qos(0);
    _broker.refuse_retain();
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    EXPECT_EQ(code_of(_client.publish("topic", "refused"sv, Qos::at_least_once)), not_supported);
    EXPECT_EQ(code_of(_client.publish("topic", "refused"sv, Qos::at_most_once, true)), not_supported);
    ASSERT_TRUE(_client.publish("topic", "marker"sv));
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::publish) == 1; }));

    const std::vector<BrokerPublish> expected {{"topic", "marker", 0, false}};
    EXPECT_EQ(_broker.publications(), expected);
}

TEST_F(TestMqttClient, test_mqttclient_v5_maximum_packet_size)
{
    // longest content types of a PUBLISH of "t" without payload; over 127 bytes the lengths take two bytes
    const std::array<PacketLimit, 2> limits {{{64, 55, 53}, {200, 189, 187}}};
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));

    for (const PacketLimit & limit : limits)
    {
        FakeBroker broker;
        broker.set_maximum_packet_size(limit.packet_size);
        ASSERT_TRUE(broker.start());
        ASSERT_NO_FATAL_FAILURE(this->connect_client(broker));
        const Properties fits_qos0 {.content_type = std::string(limit.content_type_qos0, 'x')};
        const Properties over_qos0 {.content_type = std::string(limit.content_type_qos0 + 1, 'x')};
        const Properties fits_qos1 {.content_type = std::string(limit.content_type_qos1, 'x')};
        const Properties over_qos1 {.content_type = std::string(limit.content_type_qos1 + 1, 'x')};

        EXPECT_EQ(code_of(_client.publish("t", std::string_view(std::string(limit.packet_size, 'x')))), overflow);
        EXPECT_EQ(code_of(_client.publish("t", ""sv, Qos::at_most_once, false, over_qos0)), overflow);
        EXPECT_EQ(code_of(_client.publish("t", ""sv, Qos::at_least_once, false, over_qos1)), overflow);
        ASSERT_TRUE(_client.publish("t", ""sv, Qos::at_most_once, false, fits_qos0));
        ASSERT_TRUE(_client.publish("t", ""sv, Qos::at_least_once, false, fits_qos1));
        // the SUBACK comes after the PUBACK: only a refused message wrongly kept would reach the next broker
        ASSERT_NO_FATAL_FAILURE(this->subscribe("marker"));

        const std::vector<BrokerPublish> expected {{"t", "", 0, false, fits_qos0}, {"t", "", 1, false, fits_qos1}};
        EXPECT_EQ(broker.publications(), expected);
    }
}

TEST_F(TestMqttClient, test_mqttclient_v5_refused_publication)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    _broker.refuse_publications(0x87); // not authorized
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_NO_FATAL_FAILURE(this->subscribe("topic"));

    ASSERT_TRUE(_client.publish("topic", "refused"sv, Qos::at_least_once));
    // the SUBACK of this one comes after the PUBACK
    ASSERT_NO_FATAL_FAILURE(this->subscribe("marker"));
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_NO_FATAL_FAILURE(this->subscribe("marker"));

    // the refused message is not kept to be sent again
    EXPECT_EQ(_broker.count(BrokerEvent::publish), 1u);
}

TEST_F(TestMqttClient, test_mqttclient_v5_limits_reset_by_the_next_connection)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    _broker.set_maximum_qos(0);
    _broker.set_maximum_packet_size(64);
    _broker.set_receive_maximum(1);
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    FakeBroker unrestricted;
    unrestricted.withhold_pubacks(2);
    ASSERT_TRUE(unrestricted.start());
    ASSERT_NO_FATAL_FAILURE(this->connect_client(unrestricted));

    const std::string large(64, 'x');
    EXPECT_TRUE(_client.publish("topic", std::string_view(large), Qos::at_least_once));
    EXPECT_TRUE(_client.publish("topic", std::string_view(large), Qos::at_least_once));
    // the second one does not wait for the acknowledgement of the first
    EXPECT_TRUE(pump(_client, [&] { return unrestricted.count(BrokerEvent::publish) == 2; }));

    const std::vector<BrokerPublish> expected(2, {"topic", large, 1, false});
    EXPECT_EQ(unrestricted.publications(), expected);
}

TEST_F(TestMqttClient, test_mqttclient_v5_malformed_packet_after_connack)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    _broker.withhold_pubacks(2);
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    // two messages in flight: libmosquitto reads as many packets in one call
    ASSERT_TRUE(_client.publish("topic", "first"sv, Qos::at_least_once));
    ASSERT_TRUE(_client.publish("topic", "second"sv, Qos::at_least_once));
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::publish) == 2; }));

    FakeBroker faulty;
    faulty.follow_connack_with_malformed_packet();
    ASSERT_TRUE(faulty.start());
    ASSERT_TRUE(_client.connect("127.0.0.1", faulty.port()));
    const Result<void> looped = pump_until_error(_client);

    EXPECT_EQ(code_of(looped), io_error);
    EXPECT_EQ(_handler.connections, 2);
}

TEST_F(TestMqttClient, test_mqttclient_v5_disconnect_from_the_hook_of_a_server_disconnect)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    _handler.when_disconnected = [this] {
        (void)_client.disconnect();
    };
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    _broker.disconnect_client(0x89); // server busy
    const Result<void> looped = pump_until_error(_client);

    ASSERT_FALSE(looped);
    EXPECT_EQ(looped.error().message, "mqtt loop: server disconnected: Server busy");
    EXPECT_EQ(_handler.disconnections, 1);
}

TEST_F(TestMqttClient, test_mqttclient_v5_properties_roundtrip)
{
    const Properties properties = every_property();
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_NO_FATAL_FAILURE(this->subscribe("sensors/one", Qos::at_least_once));

    ASSERT_TRUE(_client.publish("sensors/one", "qos0"sv, Qos::at_most_once, false, properties));
    ASSERT_TRUE(_client.publish("sensors/one", "qos1"sv, Qos::at_least_once, false, properties));
    ASSERT_TRUE(_client.publish("sensors/one", "none"sv, Qos::at_most_once, false, Properties {}));
    ASSERT_TRUE(pump(_client, [this] { return _handler.messages.size() == 3; }));

    const std::vector<Received> expected_messages {{"sensors/one", "qos0", Qos::at_most_once, false, properties},
                                                   {"sensors/one", "qos1", Qos::at_least_once, false, properties},
                                                   {"sensors/one", "none", Qos::at_most_once, false}};
    EXPECT_EQ(_handler.messages, expected_messages);

    const std::vector<BrokerPublish> expected_publications {{"sensors/one", "qos0", 0, false, properties},
                                                            {"sensors/one", "qos1", 1, false, properties},
                                                            {"sensors/one", "none", 0, false}};
    EXPECT_EQ(_broker.publications(), expected_publications);
}

TEST_F(TestMqttClient, test_mqttclient_v5_message_expiry_bounds)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    // the largest number of seconds four bytes hold
    const Duration longest(time::sec(4294967295));
    Properties properties;

    for (const Duration expiry : {Duration(time::sec(1)), Duration(time::milli(1001)), longest})
    {
        properties.message_expiry = expiry;
        ASSERT_TRUE(_client.publish("topic", "data"sv, Qos::at_most_once, false, properties));
    }
    for (const Duration expiry :
         {Duration(0), Duration(time::milli(999)), Duration(time::sec(-1)), Duration(longest.get() + 1)})
    {
        properties.message_expiry = expiry;
        EXPECT_EQ(code_of(_client.publish("topic", "refused"sv, Qos::at_most_once, false, properties)),
                  invalid_argument)
            << expiry.str();
    }
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::publish) == 3; }));

    std::vector<std::optional<Duration>> received;
    for (const BrokerPublish & publication : _broker.publications())
        received.push_back(publication.properties.message_expiry);
    // a fraction of a second is rounded up
    const std::vector<std::optional<Duration>> expected {Duration(time::sec(1)), Duration(time::sec(2)), longest};
    EXPECT_EQ(received, expected);
}

TEST_F(TestMqttClient, test_mqttclient_v5_invalid_properties)
{
    const std::string too_long(65536, 'x');
    const std::string longest(65535, 'x');
    // a lone continuation byte is not UTF-8
    const std::array<std::string, 3> bad_texts {std::string("\x80"), std::string("nul\0nul", 7), too_long};
    std::vector<Properties> refused;
    for (const std::string & text : bad_texts)
    {
        refused.push_back({.response_topic = text});
        refused.push_back({.content_type = text});
        refused.push_back({.user_properties = {{text, "value"}}});
        refused.push_back({.user_properties = {{"name", "value"}, {"name", text}}});
    }
    refused.push_back({.response_topic = "replies/+"});
    refused.push_back({.response_topic = "replies/#"});
    refused.push_back({.correlation_data = std::vector<uint8_t>(65536, 1)});

    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    for (size_t i = 0; i < refused.size(); ++i)
    {
        EXPECT_EQ(code_of(_client.publish("topic", "refused"sv, Qos::at_least_once, false, refused[i])),
                  invalid_argument)
            << i;
    }
    Properties largest;
    largest.content_type = longest;
    largest.correlation_data = std::vector<uint8_t>(65535, 1);
    ASSERT_TRUE(_client.publish("topic", "largest"sv, Qos::at_most_once, false, largest));
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::publish) == 1; }));

    const std::vector<BrokerPublish> expected {{"topic", "largest", 0, false, largest}};
    EXPECT_EQ(_broker.publications(), expected);
}

TEST_F(TestMqttClient, test_mqttclient_311_properties_not_supported)
{
    const std::array<Properties, 5> refused {{{.message_expiry = Duration(time::sec(1))},
                                              {.response_topic = "replies"},
                                              {.correlation_data = {1}},
                                              {.content_type = "text/plain"},
                                              {.user_properties = {{"name", "value"}}}}};
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    for (const Properties & properties : refused)
    {
        EXPECT_EQ(code_of(_client.publish("topic", "refused"sv, Qos::at_least_once, false, properties)), not_supported);
    }
    ASSERT_TRUE(_client.publish("topic", "marker"sv, Qos::at_most_once, false, Properties {}));
    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::publish) == 1; }));

    const std::vector<BrokerPublish> expected {{"topic", "marker", 0, false}};
    EXPECT_EQ(_broker.publications(), expected);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_default_clean_start_without_session)
{
    _broker.keep_sessions();
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    _client.close();
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    const std::vector<BrokerConnect> connects = _broker.connects();
    ASSERT_EQ(connects.size(), 2u);
    EXPECT_TRUE(connects[1].clean_start);
    EXPECT_EQ(connects[1].session_expiry, std::nullopt);
    EXPECT_FALSE(_client.session_resumed());
}

TEST_F(TestMqttClient, test_mqttclient_v5_session_expiry_sent)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    ASSERT_TRUE(_client.set_session_expiry(Duration(time::milli(1500))));
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    _client.close();
    // the longest one: the next value means "never expires"
    ASSERT_TRUE(_client.set_session_expiry(Duration(time::sec(4294967294))));
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    _client.close();
    ASSERT_TRUE(_client.set_session_expiry(Duration(0)));
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    const std::vector<BrokerConnect> connects = _broker.connects();
    ASSERT_EQ(connects.size(), 3u);
    EXPECT_FALSE(connects[0].clean_start);
    EXPECT_EQ(connects[0].session_expiry, 2u);
    EXPECT_FALSE(connects[1].clean_start);
    EXPECT_EQ(connects[1].session_expiry, 4294967294u);
    EXPECT_TRUE(connects[2].clean_start);
    EXPECT_EQ(connects[2].session_expiry, std::nullopt);
}

TEST_F(TestMqttClient, test_mqttclient_v5_session_kept_across_a_cut_and_a_close)
{
    std::vector<bool> resumed_in_hook;
    _handler.when_connected = [&] {
        resumed_in_hook.push_back(_client.session_resumed());
    };
    _broker.keep_sessions();
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    ASSERT_TRUE(_client.set_session_expiry(Duration(time::sec(60))));
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    EXPECT_FALSE(_client.session_resumed());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_NO_FATAL_FAILURE(this->subscribe("sensors/one", Qos::at_least_once));

    _broker.cut_client();
    ASSERT_FALSE(pump_until_error(_client));
    ASSERT_TRUE(_broker.wait(BrokerEvent::closed, 1));
    ASSERT_EQ(_broker.publish_to_sessions("sensors/one", "after the cut"), 1u);
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_TRUE(pump(_client, [this] { return _handler.messages.size() == 1; }));

    ASSERT_TRUE(_client.disconnect());
    ASSERT_FALSE(pump_until_error(_client));
    _client.close();
    ASSERT_TRUE(_broker.wait(BrokerEvent::closed, 2));
    ASSERT_EQ(_broker.publish_to_sessions("sensors/one", "after the close"), 1u);
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_TRUE(pump(_client, [this] { return _handler.messages.size() == 2; }));

    const std::vector<Received> expected {{"sensors/one", "after the cut", Qos::at_least_once, false},
                                          {"sensors/one", "after the close", Qos::at_least_once, false}};
    EXPECT_EQ(_handler.messages, expected);
    EXPECT_EQ(resumed_in_hook, (std::vector<bool> {false, true, true}));
    // no SUBSCRIBE but the first one
    EXPECT_EQ(_broker.count(BrokerEvent::subscribe), 1u);

    _client.close();
    _broker.forget_sessions();
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    EXPECT_FALSE(_client.session_resumed());
}

TEST_F(TestMqttClient, test_mqttclient_session_expiry_refused_values)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));

    EXPECT_FALSE(_client.set_session_expiry(Duration(-1)));
    EXPECT_FALSE(_client.set_session_expiry(Duration(time::sec(4294967295))));
    // rounded up to the value meaning "never expires"
    EXPECT_FALSE(_client.set_session_expiry(Duration(time::sec(4294967294) + 1)));
    EXPECT_FALSE(_client.set_session_expiry(Duration(time::sec(4294967296))));
    EXPECT_FALSE(_client.set_session_expiry(Duration(std::numeric_limits<int64_t>::max())));

    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    // the refused values left the default
    EXPECT_TRUE(_broker.connects()[0].clean_start);
    EXPECT_THROW((void)_client.set_session_expiry(Duration(time::sec(1))), std::logic_error);
}

TEST_F(TestMqttClient, test_mqttclient_session_expiry_refused_connect)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    RecordingHandler handler;

    MqttClient old_protocol("client", handler);
    ASSERT_TRUE(old_protocol.set_session_expiry(Duration(time::sec(60))));
    // a name which cannot resolve: resolving it would give another error
    EXPECT_EQ(code_of(old_protocol.connect("host.invalid", _broker.port())), not_supported);
    EXPECT_EQ(code_of(old_protocol.connect("127.0.0.1", _broker.port())), not_supported);

    MqttClient anonymous("", handler);
    ASSERT_TRUE(anonymous.set_protocol(Protocol::v5));
    ASSERT_TRUE(anonymous.set_session_expiry(Duration(time::sec(60))));
    EXPECT_EQ(code_of(anonymous.connect("host.invalid", _broker.port())), invalid_argument);
    EXPECT_EQ(code_of(anonymous.connect("127.0.0.1", _broker.port())), invalid_argument);

    EXPECT_EQ(_broker.count(BrokerEvent::connect), 0u);
}

TEST_F(TestMqttClient, test_mqttclient_setters)
{
    EXPECT_FALSE(_client.set_keepalive(Duration(time::sec(4))));
    EXPECT_FALSE(_client.set_keepalive(Duration(time::sec(65536))));
    EXPECT_TRUE(_client.set_keepalive(Duration(time::sec(5))));
    EXPECT_TRUE(_client.set_keepalive(Duration(time::sec(65535))));
    EXPECT_FALSE(_client.set_credentials("", "secret"));
    EXPECT_FALSE(_client.set_tls_context(TlsContext()));
    EXPECT_FALSE(_client.set_will("wild/#", "gone"sv));
    EXPECT_FALSE(_client.set_protocol(static_cast<Protocol>(2)));
    EXPECT_TRUE(_client.set_protocol(Protocol::v5));

    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->connect_client());

    EXPECT_THROW(_client.set_credentials("user", "secret"), std::logic_error);
    EXPECT_THROW(_client.set_tls_context(TlsContext()), std::logic_error);
    EXPECT_THROW(_client.set_will("will", "gone"sv), std::logic_error);
    EXPECT_THROW(_client.set_keepalive(Duration(time::sec(30))), std::logic_error);
    EXPECT_THROW(_client.set_protocol(Protocol::v311), std::logic_error);

    _client.close();
    EXPECT_FALSE(_client.is_connected());
    EXPECT_TRUE(_client.set_keepalive(Duration(time::sec(30))));
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_silent_broker)
{
    _broker.stay_silent();
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_client.connect("127.0.0.1", _broker.port()));

    ASSERT_TRUE(pump(_client, [this] { return _broker.count(BrokerEvent::connect) == 1; }));

    EXPECT_FALSE(_client.is_connected());
    EXPECT_EQ(code_of(_client.publish("topic", "early"sv)), closed);

    ASSERT_TRUE(_client.disconnect());
    EXPECT_EQ(code_of(pump_until_error(_client)), closed);
    EXPECT_TRUE(_broker.wait(BrokerEvent::disconnect, 1));
    EXPECT_EQ(_handler.connections, 0);
    EXPECT_EQ(_handler.disconnections, 0);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_tls_roundtrip)
{
    ASSERT_NO_FATAL_FAILURE(this->start_tls_broker());
    ASSERT_NO_FATAL_FAILURE(this->use_tls("broker.pem"));
    ASSERT_NO_FATAL_FAILURE(this->connect_client());
    ASSERT_NO_FATAL_FAILURE(this->subscribe("secured", Qos::at_least_once));

    ASSERT_TRUE(_client.publish("secured", "secret data"sv, Qos::at_least_once));
    ASSERT_TRUE(pump(_client, [this] { return !_handler.messages.empty(); }));

    const std::vector<Received> expected_messages {{"secured", "secret data", Qos::at_least_once, false}};
    EXPECT_EQ(_handler.messages, expected_messages);
    ASSERT_TRUE(_client.disconnect());
    ASSERT_TRUE(pump(_client, [this] { return _handler.disconnections == 1; }));
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_tls_reset_while_publishing)
{
    ASSERT_NO_FATAL_FAILURE(this->connect_tls_then_reset());

    ASSERT_TRUE(_client.publish("topic", "data"sv, Qos::at_least_once));
    const Result<void> looped = pump(_client, [this] {
        (void)_client.publish("topic", "data"sv, Qos::at_least_once);
        return false;
    });

    EXPECT_FALSE(looped);
    EXPECT_FALSE(_client.is_connected());
    EXPECT_EQ(_handler.disconnections, 1);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_tls_reset_then_close)
{
    ASSERT_NO_FATAL_FAILURE(this->connect_tls_then_reset());

    _client.close();

    EXPECT_FALSE(_client.is_connected());
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_tls_untrusted_certificate)
{
    ASSERT_NO_FATAL_FAILURE(this->start_tls_broker());
    Certificate other_certificate;
    PrivateKey other_key;
    ASSERT_TRUE(make_certificate(other_certificate, other_key, this->tmp_path("other.pem")));
    ASSERT_NO_FATAL_FAILURE(this->use_tls("other.pem"));

    ASSERT_TRUE(_client.connect("127.0.0.1", _broker.port()));
    const Result<void> looped = pump_until_error(_client);

    EXPECT_EQ(code_of(looped), io_error);
    EXPECT_FALSE(_client.is_connected());
    EXPECT_EQ(_handler.connections, 0);
    EXPECT_EQ(_broker.count(BrokerEvent::connect), 0u);
}

TEST_P(TestMqttClientBothVersions, test_mqttclient_tls_certificate_of_another_host)
{
    Certificate certificate;
    PrivateKey key;
    ASSERT_TRUE(make_certificate(certificate, key, this->tmp_path("broker.pem"), {"DNS:other.test"}));
    ASSERT_NO_FATAL_FAILURE(this->start_tls_broker(certificate, key));
    ASSERT_NO_FATAL_FAILURE(this->use_tls("broker.pem"));

    ASSERT_TRUE(_client.connect("127.0.0.1", _broker.port()));
    const Result<void> looped = pump_until_error(_client);

    EXPECT_EQ(code_of(looped), io_error);
    EXPECT_EQ(_handler.connections, 0);
    EXPECT_EQ(_broker.count(BrokerEvent::connect), 0u);
}

INSTANTIATE_TEST_SUITE_P(Mqtt,
                         TestMqttClientBothVersions,
                         ::testing::Values(Protocol::v311, Protocol::v5),
                         protocol_name);

} // namespace test
