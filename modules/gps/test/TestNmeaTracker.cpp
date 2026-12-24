#include <string>
#include <vector>

#include <fmt/format.h>
#include <fmt/std.h>
#include <gtest/gtest.h>

#include <sihd/gps/NmeaTracker.hpp>
#include <sihd/util/Logger.hpp>

#include "nmea_test_helpers.hpp"

namespace test
{
using namespace sihd::util;
using namespace sihd::gps;

class TestNmeaTracker: public ::testing::Test
{
    protected:
        TestNmeaTracker() { LoggerManager::stream(); }

        virtual ~TestNmeaTracker() { LoggerManager::clear_loggers(); }

        // number of epochs closed by these sentences
        int feed(const std::vector<std::string> & bodies)
        {
            int closed = 0;
            for (const std::string & body : bodies)
            {
                const Result<bool> result = _tracker.feed(nmea(body));
                EXPECT_TRUE(result.has_value()) << body;
                closed += result.value_or(false);
            }
            return closed;
        }

        static Timestamp utc(int year, int month, int day, int hour, int minute, int second)
        {
            return utc_day(year, month, day) + day_time(hour, minute, second);
        }

        // every value of a fix as one text: a mismatch shows the whole fix
        static std::string text(const Fix & fix)
        {
            const std::optional<int64_t> utc_ns = fix.utc.has_value() ? std::optional<int64_t>(fix.utc->nanoseconds())
                                                                      : std::nullopt;
            return fmt::format("utc={} position={},{},{} motion={},{} dop={},{},{} satellites={},{} mode={}",
                               utc_ns,
                               fix.latitude,
                               fix.longitude,
                               fix.altitude,
                               fix.speed,
                               fix.course,
                               fix.pdop,
                               fix.hdop,
                               fix.vdop,
                               fix.satellites_used,
                               fix.satellites_in_view,
                               static_cast<int>(fix.mode));
        }

        // fixes published while these sentences are fed
        std::vector<std::string> published(const std::vector<std::string> & bodies)
        {
            std::vector<std::string> fixes;
            for (const std::string & body : bodies)
            {
                if (this->feed({body}) == 1)
                    fixes.push_back(text(_tracker.fix()));
            }
            return fixes;
        }

        NmeaTracker _tracker;
};

TEST_F(TestNmeaTracker, test_nmeatracker_ublox_rmc_first)
{
    EXPECT_EQ(feed({"GNRMC,083559.00,A,4717.11437,N,00833.91522,E,0.004,77.52,091202,,,A,V",
                    "GNVTG,77.52,T,,M,0.004,N,0.008,K,A",
                    "GNGGA,083559.00,4717.11437,N,00833.91522,E,1,08,1.01,499.6,M,48.0,M,,",
                    "GNGSA,A,3,23,29,07,08,09,18,26,28,,,,,1.94,1.18,1.54,1",
                    "GNGSA,A,3,65,66,,,,,,,,,,,1.94,1.18,1.54,2",
                    "GPGSV,1,1,02,23,38,230,44,29,71,156,47,1",
                    "GPGSV,1,1,02,23,38,230,40,29,71,156,41,6",
                    "GLGSV,1,1,01,65,05,244,30,1",
                    "GAGSV,1,1,01,23,05,244,30,7",
                    "GBGSV,1,1,01,23,05,244,30,1",
                    "GNGLL,4717.11437,N,00833.91522,E,083559.00,A,A"}),
              0);
    EXPECT_EQ(_tracker.fix().latitude, std::nullopt);

    EXPECT_EQ(feed({"GNRMC,083600.00,A,4717.11437,N,00833.91522,E,0.004,77.52,091202,,,A,V"}), 1);

    const Fix & fix = _tracker.fix();
    EXPECT_EQ(fix.utc, utc(2002, 12, 9, 8, 35, 59));
    EXPECT_EQ(fix.latitude, degrees(47, 17.11437));
    EXPECT_EQ(fix.longitude, degrees(8, 33.91522));
    EXPECT_EQ(fix.altitude, 499.6);
    EXPECT_EQ(fix.speed, metres_per_second(0.004));
    EXPECT_EQ(fix.course, 77.52);
    EXPECT_EQ(fix.pdop, 1.94);
    EXPECT_EQ(fix.hdop, 1.18);
    EXPECT_EQ(fix.vdop, 1.54);
    EXPECT_EQ(fix.satellites_used, 8u);
    // GP 23 and 29 on two signals, GL 65, GA 23, GB 23
    EXPECT_EQ(fix.satellites_in_view, 5u);
    EXPECT_EQ(fix.mode, Fix::Mode::fix_3d);
}

TEST_F(TestNmeaTracker, test_nmeatracker_gga_first_midnight_rollover)
{
    EXPECT_EQ(feed({"GPGGA,235959.00,3352.128,S,07040.000,W,1,05,2.5,520.0,M,,,,",
                    "GPRMC,235959.00,A,3352.128,S,07040.000,W,1.5,10.0,311224,,"}),
              0);
    EXPECT_EQ(feed({"GPGGA,000000.00,3352.129,S,07040.001,W,1,05,2.5,521.0,M,,,,"}), 1);

    EXPECT_EQ(_tracker.fix().utc, utc(2024, 12, 31, 23, 59, 59));
    EXPECT_EQ(_tracker.fix().latitude, -degrees(33, 52.128));
    EXPECT_EQ(_tracker.fix().longitude, -degrees(70, 40.0));
    EXPECT_EQ(_tracker.fix().hdop, 2.5);
    EXPECT_EQ(_tracker.fix().pdop, std::nullopt);
    EXPECT_EQ(_tracker.fix().satellites_in_view, std::nullopt);

    EXPECT_EQ(feed({"GPRMC,000000.00,A,3352.129,S,07040.001,W,1.5,10.0,010125,,",
                    "GPGGA,000001.00,3352.130,S,07040.002,W,1,05,2.5,522.0,M,,,,"}),
              1);
    EXPECT_EQ(_tracker.fix().utc, utc(2025, 1, 1, 0, 0, 0));
    EXPECT_EQ(_tracker.fix().altitude, 521.0);
}

TEST_F(TestNmeaTracker, test_nmeatracker_cold_start)
{
    const std::vector<std::string> epoch = {"GPRMC,,V,,,,,,,,,,N",
                                            "GPVTG,,,,,,,,,N",
                                            "GPGGA,,,,,,0,00,99.99,,,,,,",
                                            "GPGSA,A,1,,,,,,,,,,,,,99.99,99.99,99.99",
                                            "GPGSV,1,1,00",
                                            "GPGLL,,,,,,V,N"};
    EXPECT_EQ(feed(epoch), 0);
    // the repeated type closes an epoch without time
    EXPECT_EQ(feed(epoch), 1);

    const Fix & fix = _tracker.fix();
    EXPECT_EQ(fix.utc, std::nullopt);
    EXPECT_EQ(fix.latitude, std::nullopt);
    EXPECT_EQ(fix.longitude, std::nullopt);
    EXPECT_EQ(fix.altitude, std::nullopt);
    EXPECT_EQ(fix.speed, std::nullopt);
    EXPECT_EQ(fix.hdop, 99.99);
    EXPECT_EQ(fix.satellites_used, 0u);
    EXPECT_EQ(fix.satellites_in_view, 0u);
    EXPECT_EQ(fix.mode, Fix::Mode::none);
}

TEST_F(TestNmeaTracker, test_nmeatracker_invalid_status_empties_position_and_motion)
{
    feed({"GPGGA,120000,4807.038,N,01131.000,E,1,08,0.9,545.4,M,,,,",
          "GPRMC,120000,V,4807.038,N,01131.000,E,1.0,2.0,010125,,",
          "GPGGA,120001,4807.038,N,01131.000,E,0,08,0.9,545.4,M,,,,"});

    EXPECT_EQ(_tracker.fix().utc, utc(2025, 1, 1, 12, 0, 0));
    EXPECT_EQ(_tracker.fix().latitude, std::nullopt);
    EXPECT_EQ(_tracker.fix().altitude, std::nullopt);
    EXPECT_EQ(_tracker.fix().speed, std::nullopt);
    EXPECT_EQ(_tracker.fix().course, std::nullopt);
    EXPECT_EQ(_tracker.fix().mode, Fix::Mode::none);

    feed({"GPRMC,120001,A,4807.038,N,01131.000,E,1.0,2.0,010125,,", "GPGGA,120002,,,,,1,,,,,,,,"});
    EXPECT_EQ(_tracker.fix().longitude, std::nullopt);
    EXPECT_EQ(_tracker.fix().mode, Fix::Mode::none);
}

TEST_F(TestNmeaTracker, test_nmeatracker_mode)
{
    feed(
        {"GPGGA,120000,4807.038,N,01131.000,E,1,08,0.9,,,,,,", "GPGGA,120001,4807.038,N,01131.000,E,1,08,0.9,1,M,,,,"});
    EXPECT_EQ(_tracker.fix().mode, Fix::Mode::fix_2d);

    feed({"GPGGA,120002,4807.038,N,01131.000,E,1,08,0.9,1,M,,,,"});
    EXPECT_EQ(_tracker.fix().mode, Fix::Mode::fix_3d);

    feed({"GNGSA,A,2,01,,,,,,,,,,,,,,", "GNGSA,A,1,,,,,,,,,,,,,,,", "GPGGA,120003,,,,,1,,,,,,,,"});
    EXPECT_EQ(_tracker.fix().mode, Fix::Mode::fix_2d);
}

TEST_F(TestNmeaTracker, test_nmeatracker_satellites_in_view_survives_an_epoch_without_gsv)
{
    feed({"GPRMC,120000,A,,,,,,,010125,,", "GPGSV,1,1,01,01,,,", "GPRMC,120001,A,,,,,,,010125,,"});
    EXPECT_EQ(_tracker.fix().satellites_in_view, 1u);

    EXPECT_EQ(feed({"GPRMC,120002,A,,,,,,,,,"}), 1);
    EXPECT_EQ(_tracker.fix().satellites_in_view, 1u);
}

TEST_F(TestNmeaTracker, test_nmeatracker_other_sentences_and_corrupt_ones_change_nothing)
{
    feed({"GPRMC,120000,A,4807.038,N,01131.000,E,,,010125,,"});

    EXPECT_EQ(feed({"PRMC,120005,A,,,,,,,,,", "PGRMC,120005", "PUBX,00,1", "GPZDA,120005"}), 0);
    EXPECT_FALSE(_tracker.feed("$GPRMC,120005,A,,,,,,,,,*00").has_value());
    EXPECT_FALSE(_tracker.feed(nmea("GPRMC,120005,A,,,,,,,310225,,")).has_value());
    EXPECT_FALSE(_tracker.feed(nmea("GPGGA,120005")).has_value());
    EXPECT_FALSE(_tracker.feed("noise").has_value());
    EXPECT_EQ(_tracker.fix().latitude, std::nullopt);

    EXPECT_EQ(feed({"GPRMC,120001,A,,,,,,,010125,,"}), 1);
    EXPECT_EQ(_tracker.fix().utc, utc(2025, 1, 1, 12, 0, 0));
    EXPECT_EQ(_tracker.fix().latitude, degrees(48, 7.038));
}

TEST_F(TestNmeaTracker, test_nmeatracker_reset)
{
    feed({"GPRMC,120000,A,4807.038,N,01131.000,E,,,010125,,", "GPGSV,1,1,01,01,,,", "GPRMC,120001,A,,,,,,,010125,,"});
    _tracker.reset();

    EXPECT_EQ(_tracker.fix().latitude, std::nullopt);
    EXPECT_EQ(_tracker.fix().satellites_in_view, std::nullopt);
    // nothing is pending: this one opens the first epoch
    EXPECT_EQ(feed({"GPRMC,120001,A,,,,,,,010125,,"}), 0);
}

TEST_F(TestNmeaTracker, test_nmeatracker_gsv_and_gsa_first_with_a_lost_fix)
{
    const std::vector<std::string> fixes = published({
        "GPGSV,1,1,01,01,,,",
        "GPGSA,A,3,01,,,,,,,,,,,,1.1,1.2,1.3",
        "GPGGA,120000,4807.038,N,01131.000,E,1,04,0.9,545.0,M,,,,",
        "GPRMC,120000,A,4807.038,N,01131.000,E,1.0,2.0,010125,,",
        "GPGSV,1,1,02,01,,,,02,,,",
        "GPGSA,A,3,01,02,,,,,,,,,,,2.1,2.2,2.3",
        "GPGGA,120001,4807.038,N,01131.000,E,1,05,0.9,546.0,M,,,,",
        "GPRMC,120001,A,4807.038,N,01131.000,E,1.0,2.0,010125,,",
        "GPGSV,1,1,00",
        "GPGSA,A,1,,,,,,,,,,,,,,,",
        "GPGGA,120002,,,,,0,00,,,M,,,,",
        "GPRMC,120002,V,,,,,,,010125,,",
        "GPGSV,1,1,01,01,,,",
        "GPGSA,A,3,01,,,,,,,,,,,,1.1,1.2,1.3",
        "GPGGA,120003,4807.038,N,01131.000,E,1,04,0.9,545.0,M,,,,",
    });

    Fix first;
    first.utc = utc(2025, 1, 1, 12, 0, 0);
    first.latitude = degrees(48, 7.038);
    first.longitude = degrees(11, 31.0);
    first.altitude = 545.0;
    first.speed = metres_per_second(1.0);
    first.course = 2.0;
    first.pdop = 2.1;
    first.hdop = 2.2;
    first.vdop = 2.3;
    first.satellites_used = 4;
    first.satellites_in_view = 2;
    first.mode = Fix::Mode::fix_3d;

    // its DOP, mode and satellites are those of the next cycle, which lost the fix
    Fix second;
    second.utc = utc(2025, 1, 1, 12, 0, 1);
    second.hdop = 0.9;
    second.satellites_used = 5;
    second.satellites_in_view = 0;
    second.mode = Fix::Mode::none;

    Fix lost;
    lost.utc = utc(2025, 1, 1, 12, 0, 2);
    lost.pdop = 1.1;
    lost.hdop = 1.2;
    lost.vdop = 1.3;
    lost.satellites_used = 0;
    lost.satellites_in_view = 1;
    lost.mode = Fix::Mode::none;
    EXPECT_EQ(fixes, (std::vector<std::string> {text(first), text(second), text(lost)}));
}

TEST_F(TestNmeaTracker, test_nmeatracker_stream_starting_in_the_middle_of_a_cycle)
{
    const std::vector<std::string> fixes = published({
        "GPGSA,A,3,07,,,,,,,,,,,,9.1,9.2,9.3",
        "GPGSV,2,2,05,07,,,",
        "GPRMC,120000,A,4807.038,N,01131.000,E,1.0,2.0,010125,,",
        "GPGGA,120001,4807.038,N,01131.000,E,1,04,0.9,545.0,M,,,,",
    });

    Fix first;
    first.utc = utc(2025, 1, 1, 12, 0, 0);
    first.latitude = degrees(48, 7.038);
    first.longitude = degrees(11, 31.0);
    first.speed = metres_per_second(1.0);
    first.course = 2.0;
    first.mode = Fix::Mode::fix_2d;
    EXPECT_EQ(fixes, std::vector<std::string> {text(first)});
}

TEST_F(TestNmeaTracker, test_nmeatracker_mode_none_has_no_position_nor_motion)
{
    // a valid position that the GSA calls no fix, then a speed without position
    const std::vector<std::string> fixes = published({
        "GPGGA,120000,4807.038,N,01131.000,E,1,04,0.9,545.0,M,,,,",
        "GPRMC,120000,A,4807.038,N,01131.000,E,1.0,2.0,,,",
        "GPGSA,A,1,,,,,,,,,,,,,,,",
        "GPRMC,120001,A,,,,,1.0,2.0,,,",
        "GPGGA,120001,,,,,1,04,0.9,545.0,M,,,,",
        "GPRMC,120002,A,,,,,,,,,",
    });

    Fix refused;
    refused.hdop = 0.9;
    refused.satellites_used = 4;
    refused.mode = Fix::Mode::none;
    EXPECT_EQ(fixes, (std::vector<std::string> {text(refused), text(refused)}));
}

} // namespace test
