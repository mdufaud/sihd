#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <sihd/gps/nmea.hpp>
#include <sihd/util/Logger.hpp>

#include "nmea_test_helpers.hpp"

namespace test
{
using namespace sihd::util;
using namespace sihd::gps;

class TestNmea: public ::testing::Test
{
    protected:
        TestNmea() { LoggerManager::stream(); }

        virtual ~TestNmea() { LoggerManager::clear_loggers(); }

        static Sentence sentence(std::string_view body)
        {
            const Result<Sentence> parsed = parse_sentence(nmea(body));
            EXPECT_TRUE(parsed.has_value()) << body;
            return parsed.value_or(Sentence {});
        }

        template <typename T>
        static ErrorCode code(const Result<T> & result)
        {
            return result.has_value() ? ErrorCode::none : result.error().code;
        }

        static ErrorCode gga_code(std::string_view body) { return code(parse_gga(sentence(body))); }
        static ErrorCode rmc_code(std::string_view body) { return code(parse_rmc(sentence(body))); }

        static Result<Rmc> rmc_of(std::string_view time, std::string_view date)
        {
            return parse_rmc(sentence(fmt::format("GPRMC,{},A,,,,,,,{},,", time, date)));
        }
};

TEST_F(TestNmea, test_nmea_sentence)
{
    const Result<Sentence> parsed = parse_sentence("$GPGSV,1,1,00*79\r\n");

    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->talker, "GP");
    EXPECT_EQ(parsed->type, "GSV");
    EXPECT_EQ(parsed->fields, (std::vector<std::string> {"1", "1", "00"}));
}

TEST_F(TestNmea, test_nmea_sentence_optional_checksum_and_end_of_line)
{
    for (const char *line : {"$GPGLL,,", "$GPGLL,,\n", "$GPGLL,,\r\n"})
    {
        const Result<Sentence> parsed = parse_sentence(line);

        ASSERT_TRUE(parsed.has_value()) << line;
        EXPECT_EQ(parsed->fields, (std::vector<std::string> {"", ""}));
    }

    EXPECT_TRUE(parse_sentence("$GNGSA,A,3,80,71,73,79,69,,,,,,,,1.83,1.09,1.47*17").has_value());
    EXPECT_TRUE(parse_sentence("$GPGSV,3,3,11,22,42,067,42,24,14,311,43,27,05,244,00,,,,*4d").has_value());
}

TEST_F(TestNmea, test_nmea_sentence_proprietary)
{
    const Sentence garmin = sentence("PGRMC,A,100");

    EXPECT_EQ(garmin.talker, "P");
    EXPECT_EQ(garmin.type, "GRMC");
    EXPECT_EQ(code(parse_rmc(garmin)), ErrorCode::invalid_argument);
    // "$PRMC" is not an RMC either
    EXPECT_EQ(code(parse_rmc(sentence("PRMC,,V,,,,,,,,,"))), ErrorCode::invalid_argument);
}

TEST_F(TestNmea, test_nmea_sentence_refused)
{
    for (const char *line : {"",
                             "$",
                             "GPGSV,1,1,00*79",
                             " $GPGSV,1,1,00",
                             "$GPGSV,1,1,00*78",
                             "$GPGSV,1,1,00*7",
                             "$GPGSV,1,1,00*7G",
                             "$GPGSV,1,1,00*",
                             "$GPGSV,1,1,00*79x",
                             "$GPGSV,1,1,00*79\r\n\r\n",
                             "$GPGS,1",
                             "$GPGSVX,1",
                             "$gpgsv,1",
                             "$P,1",
                             "$GPGSV,1\t",
                             "$GPGSV,$GPGSV"})
        EXPECT_EQ(code(parse_sentence(line)), ErrorCode::invalid_argument) << line;
}

TEST_F(TestNmea, test_nmea_gga)
{
    const Result<Sentence> line = parse_sentence("$GNGGA,001043.00,4404.14036,N,12118.85961,W,1,12,0.98,1113.0,M,"
                                                 "-21.3,M,,*47");
    ASSERT_TRUE(line.has_value()) << line.error().message;
    const Result<Gga> gga = parse_gga(*line);

    ASSERT_TRUE(gga.has_value());
    EXPECT_EQ(gga->time, day_time(0, 10, 43));
    EXPECT_EQ(gga->latitude, degrees(44, 4.14036));
    EXPECT_EQ(gga->longitude, -degrees(121, 18.85961));
    EXPECT_EQ(gga->quality, 1u);
    EXPECT_EQ(gga->satellites_used, 12u);
    EXPECT_EQ(gga->hdop, 0.98);
    EXPECT_EQ(gga->altitude, 1113.0);
}

TEST_F(TestNmea, test_nmea_gga_southern_eastern_below_sea_level)
{
    const Result<Gga> gga = parse_gga(sentence("GPGGA,235959.999,3352.128,S,15112.558,E,2,08,1.1,-3.5,M,22.0,M,,"));

    ASSERT_TRUE(gga.has_value());
    EXPECT_EQ(gga->time, day_time(23, 59, 59, 999));
    EXPECT_EQ(gga->latitude, -degrees(33, 52.128));
    EXPECT_EQ(gga->longitude, degrees(151, 12.558));
    EXPECT_EQ(gga->altitude, -3.5);
}

TEST_F(TestNmea, test_nmea_gga_cold_start)
{
    const Result<Gga> gga = parse_gga(sentence("GPGGA,,,,,,0,00,99.99,,,,,,"));

    ASSERT_TRUE(gga.has_value());
    EXPECT_EQ(gga->time, std::nullopt);
    EXPECT_EQ(gga->latitude, std::nullopt);
    EXPECT_EQ(gga->longitude, std::nullopt);
    EXPECT_EQ(gga->quality, 0u);
    EXPECT_EQ(gga->satellites_used, 0u);
    EXPECT_EQ(gga->hdop, 99.99);
    EXPECT_EQ(gga->altitude, std::nullopt);
}

TEST_F(TestNmea, test_nmea_gga_refused)
{
    for (const char *body :
         {"GPGGA,,,,,,0,00,99.99,,,,",     "GPGGA,240000,,,,,0,00,,,,,,",  "GPGGA,236000,,,,,0,00,,,,,,",
          "GPGGA,235961,,,,,0,00,,,,,,",   "GPGGA,12000,,,,,0,00,,,,,,",   "GPGGA,120000.x,,,,,0,00,,,,,,",
          "GPGGA,,9000.001,N,,,1,,,,,,,",  "GPGGA,,4860.000,N,,,1,,,,,,,", "GPGGA,,4807.038,E,,,1,,,,,,,",
          "GPGGA,,4807.038,,,,1,,,,,,,",   "GPGGA,,,N,,,1,,,,,,,",         "GPGGA,,807.038,N,,,1,,,,,,,",
          "GPGGA,,,,18000.001,E,1,,,,,,,", "GPGGA,,,,1131.000,E,1,,,,,,,", "GPGGA,,,,,,9,,,,,,,",
          "GPGGA,,,,,,1,-1,,,,,,",         "GPGGA,,,,,,1,,inf,,,,,",       "GPGGA,,,,,,1,,nan,,,,,",
          "GPGGA,,,,,,1,,0x1,,,,,",        "GPGGA,,,,,,1,,1e3,,,,,",       "GPGGA,,,,,,1,,1.0z,,,,,",
          "GPGGA,,,,,,1,,,--1,M,,,",       "GPGGA,,,,,,1,,,10,F,,,",       "GPRMC,,,,,,1,,,,,,,"})
        EXPECT_EQ(gga_code(body), ErrorCode::invalid_argument) << body;
}

TEST_F(TestNmea, test_nmea_rmc)
{
    const Result<Rmc> rmc = parse_rmc(sentence("GPRMC,123519.250,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W"));

    ASSERT_TRUE(rmc.has_value());
    EXPECT_EQ(rmc->time, day_time(12, 35, 19, 250));
    EXPECT_EQ(rmc->valid, true);
    EXPECT_EQ(rmc->latitude, degrees(48, 7.038));
    EXPECT_EQ(rmc->longitude, degrees(11, 31.0));
    EXPECT_EQ(rmc->speed, metres_per_second(22.4));
    EXPECT_EQ(rmc->course, 84.4);
    EXPECT_EQ(rmc->date, utc_day(1994, 3, 23));
}

TEST_F(TestNmea, test_nmea_rmc_cold_start)
{
    const Result<Rmc> rmc = parse_rmc(sentence("GPRMC,,V,,,,,,,,,,N"));

    ASSERT_TRUE(rmc.has_value());
    EXPECT_EQ(rmc->time, std::nullopt);
    EXPECT_EQ(rmc->valid, false);
    EXPECT_EQ(rmc->latitude, std::nullopt);
    EXPECT_EQ(rmc->speed, std::nullopt);
    EXPECT_EQ(rmc->date, std::nullopt);
}

TEST_F(TestNmea, test_nmea_rmc_date_and_leap_second)
{
    EXPECT_EQ(rmc_of("", "010180")->date, utc_day(1980, 1, 1));
    EXPECT_EQ(rmc_of("", "311279")->date, utc_day(2079, 12, 31));
    EXPECT_EQ(rmc_of("", "290224")->date, utc_day(2024, 2, 29));
    EXPECT_EQ(rmc_of("235960.00", "311216")->time, day_time(23, 59, 60));
}

TEST_F(TestNmea, test_nmea_rmc_refused)
{
    for (const char *body : {"GPRMC,,V,,,,,,,",
                             "GPRMC,,X,,,,,,,,",
                             "GPRMC,,A,,,,,-1,,,",
                             "GPRMC,,A,,,,,,360.1,,",
                             "GPRMC,,A,,,,,,,310224,",
                             "GPRMC,,A,,,,,,,290223,",
                             "GPRMC,,A,,,,,,,001224,",
                             "GPRMC,,A,,,,,,,011324,",
                             "GPRMC,,A,,,,,,,1324,",
                             "GPGGA,,A,,,,,,,,"})
        EXPECT_EQ(rmc_code(body), ErrorCode::invalid_argument) << body;
}

TEST_F(TestNmea, test_nmea_gsa)
{
    // NMEA 4.11: the system id follows the DOPs
    const Result<Gsa> gsa = parse_gsa(sentence("GNGSA,A,3,80,71,73,79,69,,,,,,,,1.83,1.09,1.47,2"));

    ASSERT_TRUE(gsa.has_value());
    EXPECT_EQ(gsa->mode, Fix::Mode::fix_3d);
    EXPECT_EQ(gsa->satellites, (std::vector<uint16_t> {80, 71, 73, 79, 69}));
    EXPECT_EQ(gsa->pdop, 1.83);
    EXPECT_EQ(gsa->hdop, 1.09);
    EXPECT_EQ(gsa->vdop, 1.47);
}

TEST_F(TestNmea, test_nmea_gsa_no_fix_and_refused)
{
    const Result<Gsa> gsa = parse_gsa(sentence("GPGSA,A,1,,,,,,,,,,,,,99.99,99.99,99.99"));

    ASSERT_TRUE(gsa.has_value());
    EXPECT_EQ(gsa->mode, Fix::Mode::none);
    EXPECT_TRUE(gsa->satellites.empty());
    EXPECT_EQ(code(parse_gsa(sentence("GPGSA,A,4,,,,,,,,,,,,,,,"))), ErrorCode::invalid_argument);
    EXPECT_EQ(code(parse_gsa(sentence("GPGSA,A,3,,,,,,,,,,,,,,"))), ErrorCode::invalid_argument);
}

TEST_F(TestNmea, test_nmea_gsv)
{
    // GLONASS with an NMEA 4.11 signal id, one satellite not tracked
    const Result<Gsv> gsv = parse_gsv(sentence("GLGSV,2,1,05,65,-05,111,,71,57,208,39,1"));

    ASSERT_TRUE(gsv.has_value());
    EXPECT_EQ(gsv->message_count, 2u);
    EXPECT_EQ(gsv->message_number, 1u);
    EXPECT_EQ(gsv->satellites_in_view, 5u);
    ASSERT_EQ(gsv->satellites.size(), 2u);
    EXPECT_EQ(gsv->satellites[0].id, 65u);
    EXPECT_EQ(gsv->satellites[0].elevation, -5);
    EXPECT_EQ(gsv->satellites[0].azimuth, 111u);
    EXPECT_EQ(gsv->satellites[0].snr, std::nullopt);
    EXPECT_EQ(gsv->satellites[1].id, 71u);
    EXPECT_EQ(gsv->satellites[1].snr, 39u);
}

TEST_F(TestNmea, test_nmea_gsv_padding_and_refused)
{
    const Result<Gsv> gsv = parse_gsv(sentence("GBGSV,1,1,01,401,05,244,00,,,,"));

    ASSERT_TRUE(gsv.has_value());
    ASSERT_EQ(gsv->satellites.size(), 1u);
    EXPECT_EQ(gsv->satellites[0].id, 401u);
    for (const char *body : {"GAGSV,1,1",
                             "GAGSV,0,0,00",
                             "GAGSV,1,0,00",
                             "GAGSV,1,2,00",
                             "GAGSV,1,1,01,1000,,,",
                             "GAGSV,1,1,01,01,91,,",
                             "GAGSV,1,1,01,01,,361,",
                             "GAGSV,1,1,01,01,,,100"})
        EXPECT_EQ(code(parse_gsv(sentence(body))), ErrorCode::invalid_argument) << body;
}

} // namespace test
