#include <stdexcept>

#include <gtest/gtest.h>

#include <sihd/core/Core.hpp>
#include <sihd/crypto/TlsContext.hpp>
#include <sihd/mqtt/DevMqttClient.hpp>
#include <sihd/net/IpAddr.hpp>
#include <sihd/net/Socket.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Stopwatch.hpp>
#include <sihd/util/Waitable.hpp>
#include <sihd/util/time.hpp>

#include "mqtt_test_helpers.hpp"

namespace test
{
using namespace sihd::core;
using namespace sihd::crypto;
using namespace sihd::mqtt;
using namespace sihd::util;
using namespace std::string_view_literals;
using sihd::net::IpAddr;
using sihd::net::Socket;
using sihd::sys::TmpDir;
namespace fs = sihd::sys::fs;

namespace
{

constexpr Duration wait_bound(time::sec(5));
// far over wait_bound: a test which ends did not sit through it
constexpr int never_ms = 30000;
// bounds the good start too: seconds of margin for a loaded machine
constexpr int short_timeout_ms = 2000;

using Writes = std::vector<std::string>;

constexpr std::string_view up("\x01", 1);
constexpr std::string_view down("\x00", 1);

class Recorder: public IHandler<Channel *>
{
    public:
        Recorder(Channel *channel): _channel(channel) { _channel->add_observer(this); }

        ~Recorder() { _channel->remove_observer(this); }

        void handle(Channel *channel) override
        {
            {
                auto lock = _waitable.guard();
                _writes.push_back(ArrByteView(*channel->array()).cpp_str());
            }
            _waitable.notify_all();
        }

        Writes wait(size_t count)
        {
            auto lock = _waitable.wait_for_guard(wait_bound, [&] { return _writes.size() >= count; });
            return _writes;
        }

    private:
        Channel *_channel;
        Waitable _waitable;
        Writes _writes;
};

struct Overlap
{
        std::string first;
        std::string second;
        bool overlaps;
};

Channel *channel_of(AChannelContainer *container, const std::string & name)
{
    return container->find_channel(name).value_or(nullptr);
}

} // namespace

class TestDevMqttClient: public ::testing::Test
{
    protected:
        TestDevMqttClient() { LoggerManager::stream(); }

        virtual ~TestDevMqttClient() { LoggerManager::clear_loggers(); }

        void use(Protocol protocol)
        {
            ASSERT_TRUE(_device->set_conf_str("protocol", protocol == Protocol::v5 ? "5" : "3.1.1"));
            _protocol = protocol;
        }

        void configure(int port)
        {
            ASSERT_TRUE(_device->set_conf_str("host", "127.0.0.1"));
            ASSERT_TRUE(_device->set_conf_int("port", port));
            ASSERT_TRUE(_device->set_conf_int("reconnect_interval", 10));
        }

        void start_broker()
        {
            ASSERT_TRUE(_broker.start());
            ASSERT_NO_FATAL_FAILURE(this->configure(_broker.port()));
        }

        void add_input(const std::string & name)
        {
            _core.add_channel_resizable(name, Type::TYPE_BYTE, 1, 64);
            ASSERT_TRUE(_device->add_link(name, ".." + name));
        }

        void write_input(const std::string & name, std::string_view value)
        {
            ASSERT_TRUE(channel_of(&_core, name)->write(value));
        }

        void keep_session(const std::string & client_id)
        {
            ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
            ASSERT_TRUE(_device->set_conf_str("client_id", client_id));
            ASSERT_TRUE(_device->set_conf_int("session_expiry", 60000));
            ASSERT_TRUE(_device->set_conf_int("qos", 1));
        }

        void expect_start_failure()
        {
            ASSERT_TRUE(_core.init());

            EXPECT_FALSE(_core.start());

            EXPECT_FALSE(_device->is_running());
            EXPECT_EQ(channel_of(_device, "connected")->read<bool>(0), false);
        }

        Protocol _protocol = Protocol::v311;
        FakeBroker _broker;
        Core _core;
        DevMqttClient *_device = _core.add_child<DevMqttClient>("mqtt");
};

class TestDevMqttClientBothVersions: public TestDevMqttClient,
                                     public ::testing::WithParamInterface<Protocol>
{
    protected:
        void SetUp() override { ASSERT_NO_FATAL_FAILURE(this->use(GetParam())); }
};

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_input_reaches_the_broker)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->set_conf_str("client_id", "device"));
    ASSERT_TRUE(_device->set_conf_str("username", "user"));
    ASSERT_TRUE(_device->set_conf_str("password", "secret"));
    ASSERT_TRUE(_device->set_conf_int("keepalive", 30000));
    ASSERT_TRUE(_device->set_conf_int("qos", 1));
    ASSERT_NO_FATAL_FAILURE(this->add_input("command"));
    ASSERT_TRUE(_core.init());
    ASSERT_TRUE(_core.start());

    ASSERT_NO_FATAL_FAILURE(this->write_input("command", "on"sv));
    ASSERT_NO_FATAL_FAILURE(this->write_input("command", ""sv));
    ASSERT_TRUE(_broker.wait(BrokerEvent::publish, 2));

    const std::vector<BrokerPublish> expected {{"command", "on", 1, false}, {"command", "", 1, false}};
    EXPECT_EQ(_broker.publications(), expected);
    const std::vector<BrokerConnect> connects = _broker.connects();
    ASSERT_EQ(connects.size(), 1u);
    EXPECT_EQ(connects[0].client_id, "device");
    EXPECT_EQ(connects[0].username, "user");
    EXPECT_EQ(connects[0].password, "secret");
    EXPECT_EQ(connects[0].keepalive, 30);
    EXPECT_EQ(connects[0].level, _protocol == Protocol::v5 ? 5 : 4);
    EXPECT_TRUE(_core.stop());
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_two_inputs_two_topics)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->set_conf_str("publish_prefix", "bench/one"));
    ASSERT_NO_FATAL_FAILURE(this->add_input("command"));
    Channel *level = _core.add_channel("level", Type::TYPE_INT, 1);
    ASSERT_TRUE(_device->add_link("level", "..level"));
    ASSERT_TRUE(_core.init());
    ASSERT_TRUE(_core.start());

    ASSERT_NO_FATAL_FAILURE(this->write_input("command", "on"sv));
    ASSERT_TRUE(level->write<int>(0, 0x01010101));
    ASSERT_TRUE(_broker.wait(BrokerEvent::publish, 2));

    const std::vector<BrokerPublish> expected {{"bench/one/command", "on", 0, false},
                                               {"bench/one/level", "\x01\x01\x01\x01", 0, false}};
    EXPECT_EQ(_broker.publications(), expected);
    EXPECT_TRUE(_core.stop());
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_subscription_writes_its_output)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->add_subscription("temperature", "sensors/temperature"));
    ASSERT_TRUE(_core.init());
    Recorder temperature(channel_of(_device, "temperature"));
    Recorder connected(channel_of(_device, "connected"));
    ASSERT_TRUE(_core.start());

    _broker.publish("sensors/temperature", "21.5");
    _broker.publish("sensors/temperature", "");
    _broker.publish("sensors/temperature", "");

    EXPECT_EQ(temperature.wait(3), (Writes {"21.5", "", ""}));
    EXPECT_EQ(_broker.subscriptions(), Writes {"sensors/temperature"});
    EXPECT_TRUE(_core.stop());
    EXPECT_EQ(connected.wait(2), (Writes {std::string(up), std::string(down)}));
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_oversize_payload_dropped)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->set_conf_int("buffer_capacity", 4));
    ASSERT_TRUE(_device->add_subscription("data", "data"));
    ASSERT_TRUE(_core.init());
    Recorder data(channel_of(_device, "data"));
    ASSERT_TRUE(_core.start());

    _broker.publish("data", "12345");
    _broker.publish("data", "1234");

    EXPECT_EQ(data.wait(1), Writes {"1234"});
    EXPECT_TRUE(_core.stop());
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_output_linked_to_an_existing_channel)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    Channel *external = _core.add_channel_resizable("external", Type::TYPE_BYTE, 1, 64);
    ASSERT_TRUE(_device->set_conf_int("buffer_capacity", 4));
    ASSERT_TRUE(_device->add_subscription("data", "data"));
    ASSERT_TRUE(_device->add_link("data", "..external"));
    ASSERT_TRUE(_core.init());
    Recorder received(external);
    ASSERT_TRUE(_core.start());

    // the capacity of the linked channel applies, not the configured one
    _broker.publish("data", std::string(65, 'x'));
    _broker.publish("data", "over buffer capacity");

    EXPECT_EQ(received.wait(1), Writes {"over buffer capacity"});
    EXPECT_EQ(channel_of(_device, "data"), external);
    EXPECT_TRUE(_core.stop());
    // the DISCONNECT comes last: nothing published is still on its way
    ASSERT_TRUE(_broker.wait(BrokerEvent::disconnect, 1));
    EXPECT_EQ(_broker.publications(), std::vector<BrokerPublish> {});
}

TEST_F(TestDevMqttClient, test_devmqttclient_output_linked_to_a_fixed_size_channel)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    _core.add_channel("external", Type::TYPE_BYTE, 4096);
    ASSERT_TRUE(_device->add_subscription("data", "data"));
    ASSERT_TRUE(_device->add_link("data", "..external"));

    // a fixed channel would keep the tail of a longer payload
    EXPECT_FALSE(_core.init() && _core.start());
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_start_over_tls)
{
    TmpDir tmp_dir;
    const std::string certificate_path = fs::combine(tmp_dir.path(), "broker.pem");
    Certificate certificate;
    PrivateKey key;
    ASSERT_TRUE(make_certificate(certificate, key, certificate_path));

    TlsContext context;
    ASSERT_TRUE(context.init(true));
    ASSERT_TRUE(context.set_certificate(certificate));
    ASSERT_TRUE(context.set_private_key(key));
    _broker.set_tls_context(context);

    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->set_conf_str("ca_file", certificate_path));
    ASSERT_TRUE(_device->add_subscription("data", "data"));
    ASSERT_TRUE(_core.init());
    Recorder data(channel_of(_device, "data"));
    ASSERT_TRUE(_core.start());

    _broker.publish("data", "secured");

    EXPECT_EQ(data.wait(1), Writes {"secured"});
    EXPECT_TRUE(_core.stop());
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_filter_refused_at_reconnection)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->add_subscription("data", "data"));
    ASSERT_TRUE(_device->add_subscription("extra", "extra"));
    ASSERT_TRUE(_core.init());
    Recorder data(channel_of(_device, "data"));
    ASSERT_TRUE(_core.start());
    MessageLog *log = new MessageLog();
    ASSERT_TRUE(LoggerManager::add(log));

    _broker.refuse_filter("extra");
    _broker.cut_client();

    EXPECT_TRUE(log->wait(_protocol == Protocol::v5 ? "mqtt subscription to 'extra' refused: Not authorized"
                                                    : "mqtt subscription to 'extra' refused"));
    EXPECT_TRUE(log->wait("DevMqttClient: reconnected"));
    _broker.publish("data", "still there");
    EXPECT_EQ(data.wait(1), Writes {"still there"});
    EXPECT_TRUE(_device->is_running());
    EXPECT_EQ(channel_of(_device, "connected")->read<bool>(0), true);
    EXPECT_TRUE(_core.stop());
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_wildcard_filter)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->add_subscription("rooms", "home/+/temperature"));
    ASSERT_TRUE(_device->add_subscription("garden", "garden/#"));
    ASSERT_TRUE(_core.init());
    Recorder rooms(channel_of(_device, "rooms"));
    Recorder garden(channel_of(_device, "garden"));
    ASSERT_TRUE(_core.start());

    _broker.publish("home/kitchen/humidity", "ignored");
    _broker.publish("home/kitchen/temperature", "kitchen");
    _broker.publish("garden", "parent");
    _broker.publish("garden/shed/door", "child");

    EXPECT_EQ(garden.wait(2), (Writes {"parent", "child"}));
    EXPECT_EQ(rooms.wait(1), Writes {"kitchen"});
    EXPECT_TRUE(_core.stop());
}

TEST_F(TestDevMqttClient, test_devmqttclient_refused_subscriptions)
{
    ASSERT_TRUE(_device->add_subscription("data", "data"));

    EXPECT_FALSE(_device->add_subscription("data", "other"));
    EXPECT_FALSE(_device->add_subscription("connected", "other"));
    EXPECT_FALSE(_device->add_subscription("", "other"));
    EXPECT_FALSE(_device->add_subscription("empty", ""));
    EXPECT_FALSE(_device->add_subscription("hash", "a/#/b"));
    EXPECT_FALSE(_device->add_subscription("plus", "a/b+"));
    EXPECT_FALSE(_device->add_subscription("nul", std::string("a\0b", 3)));
    EXPECT_FALSE(_device->add_subscription("utf8", "\xff"));
    EXPECT_FALSE(_device->add_subscription("shared", "$share/group/data"));
    EXPECT_TRUE(_device->add_subscription("other", "other"));
}

TEST_F(TestDevMqttClient, test_devmqttclient_overlapping_filters)
{
    const std::vector<Overlap> table {
        {"a", "a", true},
        {"a", "b", false},
        {"a", "a/b", false},
        {"a/b", "a/+", true},
        {"a/+", "+/b", true},
        {"a/+", "b/+", false},
        {"a/+", "a", false},
        {"a/+", "a/", true},
        {"a/#", "a", true},
        {"a/#", "a/b/c", true},
        {"a/#", "+", true},
        {"a/#", "b/#", false},
        {"a/+/c", "a/#", true},
        {"sensors/#", "sensors/+/temp", true},
        {"+/+", "+", false},
        {"#", "a/b", true},
        {"#", "$SYS/uptime", false},
        {"+/uptime", "$SYS/uptime", false},
        {"$SYS/#", "#", false},
        {"$SYS/#", "$SYS/uptime", true},
        {"a/$x", "a/+", true},
    };
    int index = 0;
    for (const Overlap & row : table)
    {
        for (const auto & [first, second] : {std::pair {row.first, row.second}, std::pair {row.second, row.first}})
        {
            DevMqttClient *device = _core.add_child<DevMqttClient>("overlap-" + std::to_string(index++));
            ASSERT_TRUE(device->add_subscription("first", first));

            EXPECT_EQ(device->add_subscription("second", second), !row.overlaps) << first << " and " << second;
        }
    }
}

TEST_F(TestDevMqttClient, test_devmqttclient_subscription_after_init_throws)
{
    ASSERT_TRUE(_device->init());

    EXPECT_THROW(_device->add_subscription("late", "late"), std::logic_error);

    ASSERT_TRUE(_device->reset());
    EXPECT_TRUE(_device->add_subscription("late", "late"));
}

TEST_F(TestDevMqttClient, test_devmqttclient_setters_while_running_throw)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_core.init());
    ASSERT_TRUE(_core.start());

    EXPECT_THROW(_device->set_publish_prefix("late"), std::logic_error);
    EXPECT_THROW((void)_device->set_conf_int("qos", 1), std::logic_error);
    EXPECT_THROW(_device->set_protocol("5"), std::logic_error);
    EXPECT_THROW((void)_device->set_session_expiry(0), std::logic_error);

    EXPECT_TRUE(_core.stop());
    EXPECT_TRUE(_device->set_publish_prefix("after"));
}

TEST_F(TestDevMqttClient, test_devmqttclient_refused_confs)
{
    for (const int port : {-1, 0, 65536})
        EXPECT_FALSE(_device->set_port(port)) << port;
    EXPECT_TRUE(_device->set_port(1));
    EXPECT_TRUE(_device->set_port(65535));

    EXPECT_FALSE(_device->set_qos(-1));
    EXPECT_FALSE(_device->set_qos(3));
    EXPECT_FALSE(_device->set_keepalive(4999));
    EXPECT_FALSE(_device->set_keepalive(65535001));
    EXPECT_FALSE(_device->set_buffer_capacity(0));
    EXPECT_FALSE(_device->set_connect_timeout(0));
    EXPECT_FALSE(_device->set_reconnect_interval(0));
    EXPECT_FALSE(_device->set_protocol(""));

    EXPECT_FALSE(_device->set_session_expiry(-1));
    EXPECT_FALSE(_device->set_conf_int("session_expiry", -1));
    EXPECT_TRUE(_device->set_session_expiry(0));

    EXPECT_FALSE(_device->set_protocol("3.1"));
    EXPECT_FALSE(_device->set_conf_str("protocol", "5.0"));
    EXPECT_TRUE(_device->set_protocol("5"));
    EXPECT_TRUE(_device->set_protocol("3.1.1"));
}

TEST_F(TestDevMqttClient, test_devmqttclient_default_protocol_is_311)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_core.init());
    ASSERT_TRUE(_core.start());

    const std::vector<BrokerConnect> connects = _broker.connects();
    ASSERT_EQ(connects.size(), 1u);
    EXPECT_EQ(connects[0].level, 4);
    EXPECT_TRUE(_core.stop());
}

TEST_F(TestDevMqttClient, test_devmqttclient_v5_input_over_the_maximum_packet_size)
{
    ASSERT_NO_FATAL_FAILURE(this->use(Protocol::v5));
    _broker.set_maximum_packet_size(32);
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->add_input("command"));
    ASSERT_TRUE(_core.init());
    ASSERT_TRUE(_core.start());

    ASSERT_NO_FATAL_FAILURE(this->write_input("command", std::string(32, 'x')));
    ASSERT_NO_FATAL_FAILURE(this->write_input("command", "on"sv));
    ASSERT_TRUE(_broker.wait(BrokerEvent::publish, 1));

    const std::vector<BrokerPublish> expected {{"command", "on", 0, false}};
    EXPECT_EQ(_broker.publications(), expected);
    EXPECT_TRUE(_core.stop());
}

TEST_F(TestDevMqttClient, test_devmqttclient_start_without_host)
{
    ASSERT_TRUE(_device->set_port(1883));

    this->expect_start_failure();
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_start_unreachable)
{
    // bound but not listening: the port stays ours and refuses
    Socket unlistened(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ASSERT_TRUE(unlistened.bind(IpAddr::localhost(0)));
    ASSERT_NO_FATAL_FAILURE(this->configure(unlistened.local_port().value_or(0)));
    ASSERT_TRUE(_device->set_connect_timeout(2000));

    this->expect_start_failure();
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_start_refused_connack)
{
    // not authorized, in each version
    _broker.refuse_connect(_protocol == Protocol::v5 ? 0x87 : 5);
    ASSERT_NO_FATAL_FAILURE(this->start_broker());

    this->expect_start_failure();
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_start_refused_filter)
{
    _broker.refuse_filter("secret");
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->add_subscription("open", "open"));
    ASSERT_TRUE(_device->add_subscription("secret", "secret"));

    this->expect_start_failure();

    EXPECT_TRUE(_broker.wait(BrokerEvent::closed, 1));
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_start_bounded_by_a_silent_broker)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    _broker.stay_silent();
    ASSERT_TRUE(_device->set_connect_timeout(500));
    const Stopwatch watch;

    this->expect_start_failure();

    EXPECT_LT(watch.time(), wait_bound);
    EXPECT_TRUE(_broker.wait(BrokerEvent::closed, 1));
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_reconnection_subscribes_again)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->add_subscription("data", "data"));
    ASSERT_TRUE(_core.init());
    Recorder connected(channel_of(_device, "connected"));
    Recorder data(channel_of(_device, "data"));
    ASSERT_TRUE(_core.start());

    // only a v5 broker can say goodbye: session taken over
    if (_protocol == Protocol::v5)
        _broker.disconnect_client(0x8E);
    else
        _broker.cut_client();
    ASSERT_TRUE(_broker.wait(BrokerEvent::subscribe, 2));
    _broker.publish("data", "back");

    EXPECT_EQ(data.wait(1), Writes {"back"});
    EXPECT_EQ(connected.wait(3), (Writes {std::string(up), std::string(down), std::string(up)}));
    EXPECT_EQ(_broker.subscriptions(), (Writes {"data", "data"}));
    EXPECT_TRUE(_core.stop());
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_write_while_disconnected_dropped)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->set_reconnect_interval(2000));
    ASSERT_NO_FATAL_FAILURE(this->add_input("command"));
    ASSERT_TRUE(_core.init());
    Recorder connected(channel_of(_device, "connected"));
    ASSERT_TRUE(_core.start());

    _broker.cut_client();
    ASSERT_EQ(connected.wait(2), (Writes {std::string(up), std::string(down)}));
    ASSERT_NO_FATAL_FAILURE(this->write_input("command", "lost"sv));
    ASSERT_EQ(connected.wait(3), (Writes {std::string(up), std::string(down), std::string(up)}));
    ASSERT_NO_FATAL_FAILURE(this->write_input("command", "kept"sv));
    ASSERT_TRUE(_broker.wait(BrokerEvent::publish, 1));

    const std::vector<BrokerPublish> expected {{"command", "kept", 0, false}};
    EXPECT_EQ(_broker.publications(), expected);
    EXPECT_TRUE(_core.stop());
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_unacknowledged_message_survives_a_silent_attempt)
{
    _broker.withhold_pubacks();
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->set_conf_int("qos", 1));
    ASSERT_TRUE(_device->set_conf_int("connect_timeout", short_timeout_ms));
    ASSERT_NO_FATAL_FAILURE(this->add_input("command"));
    ASSERT_TRUE(_core.init());
    Recorder connected(channel_of(_device, "connected"));
    ASSERT_TRUE(_core.start());
    ASSERT_NO_FATAL_FAILURE(this->write_input("command", "on"sv));
    ASSERT_TRUE(_broker.wait(BrokerEvent::publish, 1));

    _broker.stay_silent();
    _broker.cut_client();
    // the third CONNECT: the second attempt went unanswered until its timeout
    ASSERT_TRUE(_broker.wait(BrokerEvent::connect, 3));
    _broker.answer_again();

    ASSERT_TRUE(_broker.wait(BrokerEvent::publish, 2));
    ASSERT_EQ(connected.wait(3), (Writes {std::string(up), std::string(down), std::string(up)}));
    ASSERT_NO_FATAL_FAILURE(this->write_input("command", "next"sv));
    ASSERT_TRUE(_broker.wait(BrokerEvent::publish, 3));
    const std::vector<BrokerPublish> expected {{"command", "on", 1, false},
                                               {"command", "on", 1, false},
                                               {"command", "next", 1, false}};
    EXPECT_EQ(_broker.publications(), expected);
    EXPECT_TRUE(_core.stop());
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_stop_during_a_silent_reconnection)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->set_connect_timeout(never_ms));
    ASSERT_TRUE(_core.init());
    ASSERT_TRUE(_core.start());
    _broker.stay_silent();
    _broker.cut_client();
    ASSERT_TRUE(_broker.wait(BrokerEvent::connect, 2));
    MessageLog *log = new MessageLog();
    ASSERT_TRUE(LoggerManager::add(log));
    const Stopwatch watch;

    EXPECT_TRUE(_core.stop());

    EXPECT_LT(watch.time(), wait_bound);
    EXPECT_FALSE(_device->is_running());
    EXPECT_FALSE(log->contains("DevMqttClient: reconnected"));
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_stop_while_waiting_to_reconnect)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->set_reconnect_interval(never_ms));
    ASSERT_TRUE(_core.init());
    Recorder connected(channel_of(_device, "connected"));
    ASSERT_TRUE(_core.start());
    _broker.cut_client();
    ASSERT_EQ(connected.wait(2), (Writes {std::string(up), std::string(down)}));
    const Stopwatch watch;

    EXPECT_TRUE(_core.stop());

    EXPECT_LT(watch.time(), wait_bound);
    EXPECT_FALSE(_device->is_running());
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_stop_and_restart)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->add_input("command"));
    ASSERT_TRUE(_core.init());
    ASSERT_TRUE(_core.start());
    ASSERT_TRUE(_core.stop());
    ASSERT_TRUE(_broker.wait(BrokerEvent::disconnect, 1));

    ASSERT_TRUE(_core.start());
    ASSERT_NO_FATAL_FAILURE(this->write_input("command", "again"sv));
    ASSERT_TRUE(_broker.wait(BrokerEvent::publish, 1));

    const std::vector<BrokerPublish> expected {{"command", "again", 0, false}};
    EXPECT_EQ(_broker.publications(), expected);
    EXPECT_TRUE(_core.stop());
}

TEST_P(TestDevMqttClientBothVersions, test_devmqttclient_reset_init_start)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->add_subscription("data", "data"));
    ASSERT_TRUE(_core.init());
    ASSERT_TRUE(_core.start());
    ASSERT_TRUE(_device->stop());

    ASSERT_TRUE(_device->reset());
    ASSERT_TRUE(_device->init());
    Recorder data(channel_of(_device, "data"));
    ASSERT_TRUE(_device->start());
    _broker.publish("data", "after reset");

    EXPECT_EQ(data.wait(1), Writes {"after reset"});
    EXPECT_TRUE(_device->stop());
}

TEST_F(TestDevMqttClient, test_devmqttclient_messages_kept_while_stopped_are_received)
{
    _broker.keep_sessions();
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_NO_FATAL_FAILURE(this->keep_session("device"));
    ASSERT_TRUE(_device->add_subscription("data", "data"));
    ASSERT_TRUE(_core.init());
    Recorder data(channel_of(_device, "data"));
    ASSERT_TRUE(_core.start());
    ASSERT_TRUE(_core.stop());
    ASSERT_TRUE(_broker.wait(BrokerEvent::closed, 1));

    ASSERT_EQ(_broker.publish_to_sessions("data", "first"), 1u);
    ASSERT_EQ(_broker.publish_to_sessions("data", "second"), 1u);
    // sent in the write of the CONNACK: before the SUBACK start() waits for
    ASSERT_TRUE(_core.start());

    EXPECT_EQ(data.wait(2), (Writes {"first", "second"}));
    // subscribed again although the session is resumed
    EXPECT_EQ(_broker.subscriptions(), (Writes {"data", "data"}));
    const std::vector<BrokerConnect> connects = _broker.connects();
    ASSERT_EQ(connects.size(), 2u);
    EXPECT_FALSE(connects[1].clean_start);
    EXPECT_EQ(connects[1].session_expiry, 60u);
    EXPECT_TRUE(_core.stop());
}

TEST_F(TestDevMqttClient, test_devmqttclient_session_needs_v5)
{
    ASSERT_NO_FATAL_FAILURE(this->start_broker());
    ASSERT_TRUE(_device->set_conf_str("client_id", "device"));
    ASSERT_TRUE(_device->set_conf_int("session_expiry", 60000));
    MessageLog *log = new MessageLog();
    ASSERT_TRUE(LoggerManager::add(log));

    this->expect_start_failure();

    EXPECT_TRUE(log->wait("mqtt connect: a session expiry needs MQTT 5"));
    EXPECT_EQ(_broker.count(BrokerEvent::connect), 0u);
}

INSTANTIATE_TEST_SUITE_P(Mqtt,
                         TestDevMqttClientBothVersions,
                         ::testing::Values(Protocol::v311, Protocol::v5),
                         protocol_name);

} // namespace test
