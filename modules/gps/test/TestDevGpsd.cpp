#include <array>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include <sihd/core/ChannelWaiter.hpp>
#include <sihd/core/Core.hpp>
#include <sihd/gps/DevGpsd.hpp>
#include <sihd/gps/DevNmea.hpp>
#include <sihd/net/Socket.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Result.hpp>

#include "dev_test_helpers.hpp"
#include "listener/make_listener.hpp"
#include "nmea_test_helpers.hpp"

namespace test
{
using namespace sihd::core;
using namespace sihd::gps;
using namespace sihd::net;
using namespace sihd::util;

class TestDevGpsd: public ::testing::Test
{
    protected:
        TestDevGpsd() { LoggerManager::stream(); }

        virtual ~TestDevGpsd() { LoggerManager::clear_loggers(); }

        virtual void SetUp()
        {
            make_listener(_server, IpAddr::localhost(0));
            _gpsd = _core.add_child<DevGpsd>("gpsd");
            _gpsd->set_host("127.0.0.1");
            _gpsd->set_port(_server.local_port().value_or(0));
            _gpsd->set_poll_timeout(1);
            _gpsd->set_connect_timeout(2000);
            _gpsd->set_reconnect_interval(50);
        }

        virtual void TearDown() {}

        void start()
        {
            ASSERT_TRUE(_core.init());
            ASSERT_TRUE(_core.start());
            _connected = _gpsd->find_channel("connected").value_or(nullptr);
            ASSERT_NE(_connected, nullptr);
        }

        Socket accept_client()
        {
            Socket client(_server.accept(5000).value_or(-1));
            EXPECT_TRUE(client.set_recv_timeout(5000).has_value());
            return client;
        }

        // up to the end of line, or what came before an error
        static std::string receive_line(Socket & client)
        {
            std::string line;
            std::array<char, 128> buffer {};
            while (!line.ends_with('\n'))
            {
                const size_t received = client.receive(buffer.data(), buffer.size()).value_or(0);
                if (received == 0)
                    break;
                line.append(buffer.data(), received);
            }
            return line;
        }

        static std::string gga(const std::string & time)
        {
            return nmea("GNGGA," + time + ",4717.11437,N,00833.91522,E,1,08,1.01,499.6,M,48.0,M,,");
        }

        const std::string _watch = "?WATCH={\"enable\":true,\"nmea\":true}\n";
        Socket _server;
        Core _core;
        DevGpsd *_gpsd = nullptr;
        Channel *_connected = nullptr;
};

TEST_F(TestDevGpsd, test_watch_is_sent_on_connection)
{
    this->start();
    Socket client = this->accept_client();

    EXPECT_EQ(receive_line(client), _watch);

    ASSERT_TRUE(_core.stop());
}

TEST_F(TestDevGpsd, test_watch_names_the_device)
{
    ASSERT_TRUE(_gpsd->set_conf_str("device", "/dev/ttyUSB0").has_value());
    this->start();
    Socket client = this->accept_client();

    EXPECT_EQ(receive_line(client), "?WATCH={\"enable\":true,\"nmea\":true,\"device\":\"/dev/ttyUSB0\"}\n");

    ASSERT_TRUE(_core.stop());
}

TEST_F(TestDevGpsd, test_nmea_reaches_the_ports_of_a_linked_decoder)
{
    auto *decoder = _core.add_child<DevNmea>("nmea");
    ASSERT_TRUE(decoder->add_link("rx", "..gpsd.rx"));
    this->start();
    Socket client = this->accept_client();
    ASSERT_EQ(receive_line(client), _watch);
    ChannelWaiter fix_waiter(decoder->find_channel("utc").value());

    const std::string stream = "{\"class\":\"VERSION\",\"release\":\"3.25\"}\r\n" + gga("083559.00") + gga("083600.00");
    ASSERT_TRUE(client.send_all(stream).has_value());

    // prev: the fix may be published before this call
    ASSERT_TRUE(fix_waiter.prev_wait_for(std::chrono::seconds(5)));
    const Ports expected = {.latitude = degrees(47, 17.11437),
                            .longitude = degrees(8, 33.91522),
                            .altitude = 499.6,
                            .hdop = 1.01,
                            .mode = 3,
                            .used = 8};
    EXPECT_EQ(read_ports(*decoder), expected.text());
    ASSERT_TRUE(_core.stop());
}

TEST_F(TestDevGpsd, test_watch_is_sent_again_after_a_reconnection)
{
    this->start();
    Socket first = this->accept_client();
    ASSERT_EQ(receive_line(first), _watch);

    ASSERT_TRUE(first.close().has_value());
    Socket second = this->accept_client();

    EXPECT_EQ(receive_line(second), _watch);
    ASSERT_TRUE(_core.stop());
}

TEST_F(TestDevGpsd, test_stop_while_connected)
{
    this->start();
    Socket client = this->accept_client();
    ASSERT_EQ(receive_line(client), _watch);
    ASSERT_EQ(_connected->read<bool>(0), true);

    ASSERT_TRUE(_core.stop());

    EXPECT_FALSE(_gpsd->is_running());
    EXPECT_EQ(_connected->read<bool>(0), false);
    std::array<char, 16> buffer {};
    EXPECT_EQ(client.receive(buffer.data(), buffer.size()).value_or(1), 0u);
}

TEST_F(TestDevGpsd, test_restart_sends_watch_once_again)
{
    this->start();
    Socket first = this->accept_client();
    ASSERT_EQ(receive_line(first), _watch);

    ASSERT_TRUE(_core.stop());
    ASSERT_TRUE(_core.start());
    Socket second = this->accept_client();

    EXPECT_EQ(receive_line(second), _watch);
    ASSERT_TRUE(_core.stop());
}

TEST_F(TestDevGpsd, test_refused_device)
{
    EXPECT_FALSE(_gpsd->set_device("/dev/tty\"USB0"));
    EXPECT_FALSE(_gpsd->set_device("COM\\3"));
    EXPECT_FALSE(_gpsd->set_device("/dev/ttyUSB0\n"));
    EXPECT_FALSE(_gpsd->set_device("/dev/tty\x7f"));

    auto refused = _gpsd->set_conf_str("device", "a\tb");
    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error().code, ErrorCode::invalid_argument);
    EXPECT_TRUE(_gpsd->set_device("tcp://192.168.0.1:2000"));
}

TEST_F(TestDevGpsd, test_device_cannot_change_while_running)
{
    this->start();
    Socket client = this->accept_client();
    ASSERT_EQ(receive_line(client), _watch);

    EXPECT_THROW(_gpsd->set_device("/dev/ttyUSB1"), std::logic_error);
    EXPECT_THROW((void)_gpsd->set_conf_str("device", "/dev/ttyUSB1"), std::logic_error);

    ASSERT_TRUE(_core.stop());
    EXPECT_TRUE(_gpsd->set_device("/dev/ttyUSB1"));
}

TEST_F(TestDevGpsd, test_reset_then_init_and_start_again)
{
    this->start();
    Socket first = this->accept_client();
    ASSERT_EQ(receive_line(first), _watch);

    ASSERT_TRUE(_gpsd->stop());
    ASSERT_TRUE(_gpsd->reset());
    ASSERT_TRUE(_gpsd->init());
    ASSERT_TRUE(_gpsd->start());
    Socket second = this->accept_client();

    EXPECT_EQ(receive_line(second), _watch);
    ASSERT_TRUE(_core.stop());
}

} // namespace test
