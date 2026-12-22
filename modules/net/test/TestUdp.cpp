#include <gtest/gtest.h>

#include <sihd/net/INetReceiver.hpp>
#include <sihd/net/UdpReceiver.hpp>
#include <sihd/net/UdpSender.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/util/Array.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Synchronizer.hpp>
#include <sihd/util/Worker.hpp>
#include <sihd/util/build.hpp>

#include "net_test_helpers.hpp"

using namespace sihd::util;

namespace test
{
SIHD_LOGGER;
using namespace sihd::net;
class TestUdp: public ::testing::Test
{
    protected:
        TestUdp() { LoggerManager::stream(); }

        virtual ~TestUdp() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}
};

TEST_F(TestUdp, test_udp_receiver_run)
{
    ArrInt array_send = {1, 2, 3, 4, 5, 6};
    ArrInt array_rcv(array_send.size());
    UdpSender sender("udp-sender");
    UdpReceiver receiver("udp-receiver");

    EXPECT_TRUE(receiver.open_and_bind({"127.0.0.1", 0}).has_value());
    EXPECT_TRUE(sender.open_and_connect(bound_address(receiver.socket())).has_value());

    Synchronizer start_sync(2);
    ssize_t receive_ret = -1;
    Handler<INetReceiver *> handler([&receive_ret, &array_rcv, &start_sync](INetReceiver *rcv) {
        receive_ret = (ssize_t)rcv->receive(array_rcv).value_or(0);
        SIHD_LOG(debug, "Data received: {} - {} bytes", array_rcv.str(' '), array_rcv.byte_size());
        (void)start_sync.sync(std::chrono::milliseconds(500));
    });
    receiver.add_observer(&handler);
    receiver.set_poll_timeout(1);
    Worker worker([&receiver] { return receiver.start(); });
    SIHD_LOG(debug, "Starting receiver");
    EXPECT_TRUE(worker.start_sync_worker("receiver"));

    SIHD_LOG(debug, "Sending: {} ({} bytes)", array_send.str(','), array_send.byte_size());
    EXPECT_EQ(sender.send(array_send), (ssize_t)array_send.byte_size());

    EXPECT_TRUE(start_sync.sync(std::chrono::milliseconds(500)));

    EXPECT_TRUE(array_rcv.is_equal(array_send));

    receiver.stop();
    EXPECT_TRUE(worker.stop_worker());
}

TEST_F(TestUdp, test_udp_receiver_refused_bind_closes_the_socket)
{
    UdpReceiver receiver("udp-receiver");

    // documentation range: no local interface holds it
    const auto bound = receiver.open_and_bind(IpAddr("192.0.2.1", 0));

    ASSERT_FALSE(bound.has_value());
    EXPECT_FALSE(receiver.socket().is_open());
}

TEST_F(TestUdp, test_udp_sendrcv_connect)
{
    ArrChar array_rcv(40);

    UdpSender sender("udp-sender");
    UdpReceiver receiver("udp-receiver");

    EXPECT_TRUE(receiver.open_and_bind(IpAddr::localhost(0)).has_value());
    EXPECT_TRUE(sender.open_and_connect(bound_address(receiver.socket())).has_value());

    EXPECT_TRUE(receiver.socket_opened());
    EXPECT_TRUE(receiver.socket().set_blocking(false));
    EXPECT_TRUE(sender.socket_opened());

    Handler<INetReceiver *> handler([&array_rcv](INetReceiver *rcv) {
        (void)rcv->receive(array_rcv);
        SIHD_LOG(debug, "Data received: {} - {} bytes", array_rcv.str(), array_rcv.byte_size());
    });
    receiver.add_observer(&handler);

    const char helloworld[] = "hello world";
    EXPECT_EQ(sender.send(helloworld), (ssize_t)strlen(helloworld));
    EXPECT_EQ(receiver.receive(array_rcv), (ssize_t)strlen(helloworld));

    EXPECT_TRUE(array_rcv.is_equal(helloworld));
    EXPECT_EQ(array_rcv.size(), strlen(helloworld));

    const char hello[] = "hello";
    EXPECT_EQ(sender.send(hello), (ssize_t)strlen(hello));
    EXPECT_TRUE(receiver.poll(10));

    EXPECT_TRUE(array_rcv.is_equal(hello));
    EXPECT_EQ(array_rcv.size(), strlen(hello));
}

TEST_F(TestUdp, test_udp_sendrcv_broadcast)
{
    const char helloworld[] = "hello world";
    ArrChar array_rcv(40);

    UdpSender sender("udp-sender");
    EXPECT_TRUE(sender.open_socket().has_value());
    EXPECT_TRUE(sender.socket_opened());
    EXPECT_TRUE(sender.socket().set_broadcast(true));

    IpAddr any_ip(0);
    UdpReceiver receiver("udp-receiver");
    EXPECT_TRUE(receiver.open_and_bind(any_ip).has_value());
    EXPECT_TRUE(receiver.socket_opened());

    const int port = receiver.socket().local_port().value_or(0);
    EXPECT_EQ(sender.send_to({"127.255.255.255", port}, helloworld), (ssize_t)strlen(helloworld));

    IpAddr iprcv;
    (void)receiver.receive(iprcv, array_rcv);
    EXPECT_EQ(iprcv.str(), "127.0.0.1");

    EXPECT_TRUE(array_rcv.is_equal(helloworld));
    EXPECT_EQ(array_rcv.size(), strlen(helloworld));
}

TEST_F(TestUdp, test_udp_receiver_poll_timeout_and_unbound_errors)
{
    UdpReceiver receiver("udp-receiver");

    ArrChar array_rcv(64);
    auto unbound = receiver.receive(array_rcv);
    ASSERT_FALSE(unbound.has_value());
    EXPECT_EQ(unbound.error().code, ErrorCode::closed);

    EXPECT_FALSE(receiver.poll(20));

    ASSERT_TRUE(receiver.open_and_bind(IpAddr("127.0.0.1", 0)).has_value());
    const int port = receiver.socket().local_port().value();
    ASSERT_GT(port, 0);

    EXPECT_FALSE(receiver.poll(20));

    UdpSender sender("udp-sender");
    ASSERT_TRUE(sender.open_and_connect({"127.0.0.1", port}).has_value());
    const char msg[] = "wake";
    ASSERT_EQ(sender.send(msg), (ssize_t)strlen(msg));
    EXPECT_TRUE(receiver.poll(1000));

    EXPECT_TRUE(receiver.close().has_value());
    EXPECT_TRUE(sender.close().has_value());
}

TEST_F(TestUdp, test_udp_receiver_owns_its_port_unless_sharing_is_enabled)
{
    UdpReceiver exclusive("udp-exclusive");
    UdpReceiver intruder("udp-intruder");
    UdpReceiver first_shared("udp-first-shared");
    UdpReceiver second_shared("udp-second-shared");
    ASSERT_TRUE(exclusive.open_and_bind(IpAddr::localhost(0)).has_value());
    ASSERT_TRUE(first_shared.set_reuseaddr(true));
    ASSERT_TRUE(second_shared.set_reuseaddr(true));
    ASSERT_TRUE(first_shared.open_and_bind(IpAddr::localhost(0)).has_value());

    const auto intruded = intruder.open_and_bind(bound_address(exclusive.socket()));
    const auto shared = second_shared.open_and_bind(bound_address(first_shared.socket()));

    EXPECT_FALSE(intruded.has_value());
    EXPECT_TRUE(shared.has_value());
}

TEST_F(TestUdp, test_udp_unix_roundtrip)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "AF_UNIX datagram is not supported by winsock";

    sihd::sys::TmpDir dir;
    const std::string path = sihd::sys::fs::combine({dir.path(), "udp.sock"});

    UdpSender sender("udp-unix-sender");
    UdpReceiver receiver("udp-unix-receiver");

    ASSERT_TRUE(receiver.open_unix_and_bind(path).has_value());
    ASSERT_TRUE(sender.open_unix_and_connect(path).has_value());

    const char helloworld[] = "hello unix dgram";
    ArrChar array_rcv(64);
    ASSERT_EQ(sender.send(helloworld), (ssize_t)strlen(helloworld));
    EXPECT_EQ(receiver.receive(array_rcv), (ssize_t)strlen(helloworld));
    EXPECT_TRUE(array_rcv.is_equal(helloworld));

    EXPECT_TRUE(receiver.close().has_value());
    EXPECT_TRUE(sender.close().has_value());
}

} // namespace test
