#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <sihd/core/Core.hpp>
#include <sihd/gps/DevNmea.hpp>
#include <sihd/net/DevTcpClient.hpp>
#include <sihd/net/DevUdpReceiver.hpp>
#include <sihd/sys/DevSerial.hpp>
#include <sihd/util/Array.hpp>
#include <sihd/util/Handler.hpp>
#include <sihd/util/Logger.hpp>

#include "dev_test_helpers.hpp"
#include "nmea_test_helpers.hpp"

namespace test
{
using namespace sihd::core;
using namespace sihd::gps;
using namespace sihd::util;

class TestDevNmea: public ::testing::Test
{
    protected:
        TestDevNmea() { LoggerManager::stream(); }

        virtual ~TestDevNmea() { LoggerManager::clear_loggers(); }

        virtual void SetUp() { _dev = _core.add_child<DevNmea>("nmea"); }

        virtual void TearDown() {}

        void start()
        {
            ASSERT_TRUE(_core.init());
            ASSERT_TRUE(_core.start());
            _rx = _dev->find_channel("rx").value_or(nullptr);
            ASSERT_NE(_rx, nullptr);
            _dev->find_channel("utc").value()->add_observer(&_tick);
        }

        void write(Channel *channel, const std::string & chunk) { ASSERT_TRUE(channel->write(ArrByteView(chunk))); }

        void write(const std::string & chunk) { this->write(_rx, chunk); }

        static std::string gga(const std::string & time, const std::string & latitude = "4717.11437")
        {
            return nmea("GNGGA," + time + "," + latitude + ",N,00833.91522,E,1,08,1.01,499.6,M,48.0,M,,");
        }

        static std::string gga_ports(double latitude_minutes = 17.11437)
        {
            return Ports {.latitude = degrees(47, latitude_minutes),
                          .longitude = degrees(8, 33.91522),
                          .altitude = 499.6,
                          .hdop = 1.01,
                          .mode = 3,
                          .used = 8}
                .text();
        }

        Core _core;
        DevNmea *_dev = nullptr;
        Channel *_rx = nullptr;
        std::vector<std::string> _fixes;
        Handler<Channel *> _tick {[this](Channel *) { _fixes.push_back(read_ports(*_dev)); }};
};

TEST_F(TestDevNmea, test_every_port_of_a_complete_fix)
{
    this->start();

    this->write(nmea("GNRMC,083559.00,A,4717.11437,N,00833.91522,E,0.004,77.52,091202,,,A,V") + gga("083559.00")
                + nmea("GNGSA,A,3,23,29,,,,,,,,,,,1.94,1.18,1.54,1") + nmea("GPGSV,1,1,02,23,38,230,44,29,71,156,47")
                + gga("083600.00"));

    const Ports expected = {.latitude = degrees(47, 17.11437),
                            .longitude = degrees(8, 33.91522),
                            .altitude = 499.6,
                            .speed = metres_per_second(0.004),
                            .course = 77.52,
                            .pdop = 1.94,
                            .hdop = 1.18,
                            .vdop = 1.54,
                            .mode = 3,
                            .used = 8,
                            .in_view = 2,
                            .utc = (utc_day(2002, 12, 9) + day_time(8, 35, 59)).nanoseconds()};
    EXPECT_EQ(_fixes, std::vector<std::string> {expected.text()});
}

TEST_F(TestDevNmea, test_unknown_values)
{
    this->start();

    this->write(nmea("GNGGA,083559.00,,,,,0,,,,M,,M,,") + nmea("GNGGA,083600.00,,,,,0,,,,M,,M,,"));

    EXPECT_EQ(_fixes, std::vector<std::string> {Ports {}.text()});
}

TEST_F(TestDevNmea, test_every_port_notifies_once_per_fix)
{
    this->start();
    std::vector<std::string> notified;
    Handler<Channel *> record([&](Channel *channel) { notified.push_back(channel->name()); });
    for (const char *name : {"position", "motion", "dop", "mode", "satellites", "utc"})
        _dev->find_channel(name).value()->add_observer(&record);

    this->write(gga("083559.00") + gga("083600.00") + gga("083601.00"));

    const std::vector<std::string> expected = {"position",
                                               "motion",
                                               "dop",
                                               "mode",
                                               "satellites",
                                               "utc",
                                               "position",
                                               "motion",
                                               "dop",
                                               "mode",
                                               "satellites",
                                               "utc"};
    EXPECT_EQ(notified, expected);
    EXPECT_EQ(_fixes, (std::vector<std::string> {gga_ports(), gga_ports()}));
}

TEST_F(TestDevNmea, test_chunks_cut_inside_a_sentence_and_its_end_of_line)
{
    this->start();
    const std::string first = gga("083559.00");
    const std::string second = gga("083600.00");

    this->write(first.substr(0, 10));
    // between '\r' and '\n'
    this->write(first.substr(10, first.size() - 11));
    this->write("\n");
    this->write(second.substr(0, second.size() - 1));
    EXPECT_EQ(_fixes, std::vector<std::string> {});
    this->write("\n");

    EXPECT_EQ(_fixes, std::vector<std::string> {gga_ports()});
}

TEST_F(TestDevNmea, test_the_same_chunk_twice)
{
    this->start();

    this->write(gga("083559.00"));
    this->write(gga("083559.00"));

    EXPECT_EQ(_fixes, std::vector<std::string> {gga_ports()});
}

TEST_F(TestDevNmea, test_noise_is_ignored)
{
    this->start();

    this->write("\r\n\n{\"class\":\"VERSION\"}\r\n!AIVDM,1,1,,A,13aG?P0P00PD;88MD5MTDww@2<0L,0*6D\r\ngarbage\n");
    this->write(gga("083559.00") + "noise\n" + gga("083600.00"));

    EXPECT_EQ(_fixes, std::vector<std::string> {gga_ports()});
}

TEST_F(TestDevNmea, test_longest_line_is_decoded)
{
    this->start();
    // 512 bytes before '\n': the trailing extra fields are ignored by the parser
    std::string body = "GNGGA,083559.00,4717.11437,N,00833.91522,E,1,08,1.01,499.6,M,48.0,M,,";
    body.resize(512 - std::string_view("$*hh\r").size(), ',');
    const std::string longest = nmea(body);
    ASSERT_EQ(longest.size(), 513u);

    this->write(longest + gga("083600.00"));

    EXPECT_EQ(_fixes, std::vector<std::string> {gga_ports()});
}

TEST_F(TestDevNmea, test_overlong_line_is_dropped_up_to_its_end)
{
    this->start();
    std::string body = "GNGGA,083558.00,4700.00000,N,00833.91522,E,1,08,1.01,499.6,M,48.0,M,,";
    body.resize(513 - std::string_view("$*hh\r").size(), ',');

    this->write(nmea(body));
    this->write("{" + std::string(1000, 'x'));
    // the tail of a dropped line is not a new line
    this->write(std::string(1000, 'x') + gga("083557.00"));
    EXPECT_EQ(_fixes, std::vector<std::string> {});
    this->write(gga("083559.00") + gga("083600.00"));

    EXPECT_EQ(_fixes, std::vector<std::string> {gga_ports()});
}

TEST_F(TestDevNmea, test_corrupt_sentence_is_skipped)
{
    this->start();
    std::string corrupt = gga("083559.50", "4700.00000");
    corrupt[corrupt.size() - 3] = corrupt[corrupt.size() - 3] == '0' ? '1' : '0';

    this->write(gga("083559.00") + corrupt + gga("083600.00"));

    EXPECT_EQ(_fixes, std::vector<std::string> {gga_ports()});
}

TEST_F(TestDevNmea, test_restart_clears_the_half_line_and_the_pending_epoch)
{
    this->start();
    const std::string cut = gga("083558.00", "4701.00000");
    this->write(gga("083557.00", "4700.00000"));
    this->write(cut.substr(0, 20));

    ASSERT_TRUE(_core.stop());
    this->write(gga("083550.00") + gga("083551.00"));
    ASSERT_TRUE(_core.start());
    this->write(cut.substr(20) + gga("083559.00"));
    EXPECT_EQ(_fixes, std::vector<std::string> {});
    this->write(gga("083600.00"));

    EXPECT_EQ(_fixes, std::vector<std::string> {gga_ports()});
}

TEST_F(TestDevNmea, test_rx_linked_to_a_channel_of_another_device)
{
    _core.add_child<sihd::sys::DevSerial>("serial");
    _core.add_child<sihd::net::DevTcpClient>("tcp");
    _core.add_child<sihd::net::DevUdpReceiver>("udp");
    ASSERT_TRUE(_dev->add_link("rx", "..serial.rx"));
    auto *from_tcp = _core.add_child<DevNmea>("from_tcp");
    ASSERT_TRUE(from_tcp->add_link("rx", "..tcp.rx"));
    auto *from_udp = _core.add_child<DevNmea>("from_udp");
    ASSERT_TRUE(from_udp->add_link("rx", "..udp.rx"));
    ASSERT_TRUE(_core.init());

    // the sources stay stopped: only their channels are needed
    for (auto [decoder, source] : {std::pair {_dev, "serial.rx"}, {from_tcp, "tcp.rx"}, {from_udp, "udp.rx"}})
    {
        ASSERT_TRUE(decoder->start()) << source;
        Channel *rx = _core.find_channel(source).value_or(nullptr);
        ASSERT_NE(rx, nullptr) << source;

        this->write(rx, gga("083559.00") + gga("083600.00"));

        EXPECT_EQ(read_ports(*decoder), gga_ports()) << source;
        ASSERT_TRUE(decoder->stop()) << source;
    }
}

TEST_F(TestDevNmea, test_conf)
{
    EXPECT_TRUE(_dev->set_conf_int("buffer_capacity", 16).has_value());
    EXPECT_FALSE(_dev->set_buffer_capacity(0));
    EXPECT_FALSE(_dev->set_buffer_capacity(-1));
}

TEST_F(TestDevNmea, test_reset_then_init_and_start_again)
{
    this->start();
    this->write(gga("083557.00", "4700.00000"));

    ASSERT_TRUE(_dev->stop());
    ASSERT_TRUE(_dev->reset());
    ASSERT_TRUE(_dev->init());
    ASSERT_TRUE(_dev->start());
    _rx = _dev->find_channel("rx").value_or(nullptr);
    ASSERT_NE(_rx, nullptr);
    _dev->find_channel("utc").value()->add_observer(&_tick);
    this->write(gga("083559.00") + gga("083600.00"));

    EXPECT_EQ(_fixes, std::vector<std::string> {gga_ports()});
}

} // namespace test
