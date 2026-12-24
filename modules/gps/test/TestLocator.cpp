#include <cmath>
#include <limits>
#include <stdexcept>

#include <gtest/gtest.h>

#include <sihd/gps/Locator.hpp>
#include <sihd/util/Clocks.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/time.hpp>

#include "../src/LocationReading.hpp"
#include "dev_test_helpers.hpp"

namespace test
{
using namespace sihd::gps;
using namespace sihd::util;

class TestLocator: public ::testing::Test
{
    protected:
        TestLocator() { LoggerManager::stream(); }

        virtual ~TestLocator() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}

        static void expect_quick_refusal(Locator & locator)
        {
            const SteadyClock clock;
            const Timestamp before = clock.now();

            EXPECT_FALSE(locator.start());

            EXPECT_LT(Duration(clock.now() - before), Duration(time::seconds(2)));
            EXPECT_FALSE(locator.is_running());
            EXPECT_FALSE(locator.last_fix().has_value());
        }

        // 1970-01-01 in ticks of 100 nanoseconds since 1601-01-01
        static constexpr int64_t unix_epoch_ticks = 116444736000000000;
};

TEST_F(TestLocator, test_supported_on_windows_only)
{
    EXPECT_EQ(Locator::supported, build::is_windows);
}

TEST_F(TestLocator, test_settings)
{
    Locator locator("locator");

    EXPECT_TRUE(locator.set_report_interval(Duration(0)));
    EXPECT_TRUE(locator.set_report_interval(Duration(time::milli(500))));
    EXPECT_FALSE(locator.set_report_interval(Duration(-1)));
    EXPECT_TRUE(locator.set_high_accuracy(true));
    EXPECT_TRUE(locator.set_high_accuracy(false));
}

TEST_F(TestLocator, test_conf)
{
    Locator locator("locator");

    EXPECT_TRUE(locator.set_conf_int("report_interval", 500).has_value());
    EXPECT_TRUE(locator.set_conf("high_accuracy", true).has_value());

    auto refused = locator.set_conf_int("report_interval", -1);
    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error().code, ErrorCode::invalid_argument);
}

TEST_F(TestLocator, test_refused_setting_does_not_log)
{
    Locator locator("locator");
    testing::internal::CaptureStderr();

    const bool accepted = locator.set_report_interval(Duration(-1));

    EXPECT_EQ(testing::internal::GetCapturedStderr(), "");
    EXPECT_FALSE(accepted);
}

TEST_F(TestLocator, test_refused_start_returns_quickly_and_again)
{
    if (may_have_location_service())
        GTEST_SKIP() << "windows may have a location service";

    Locator locator("locator");

    expect_quick_refusal(locator);
    expect_quick_refusal(locator);
}

TEST_F(TestLocator, test_stop_before_start)
{
    if (may_have_location_service())
        GTEST_SKIP() << "windows may have a location service";

    Locator locator("locator");

    EXPECT_TRUE(locator.stop());
    expect_quick_refusal(locator);
    // a failed start leaves nothing to stop
    EXPECT_FALSE(locator.stop());
}

TEST_F(TestLocator, test_ticks_to_utc)
{
    EXPECT_EQ(ticks_to_utc(unix_epoch_ticks), Timestamp(0));
    EXPECT_EQ(ticks_to_utc(unix_epoch_ticks + 1), Timestamp(100));
    // 2024-01-01T00:00:00Z is 1704067200 seconds after the unix epoch
    EXPECT_EQ(ticks_to_utc(133485408000000000), Timestamp(1704067200000000000));
    EXPECT_EQ(ticks_to_utc(0), std::nullopt);
    EXPECT_EQ(ticks_to_utc(unix_epoch_ticks - 1), std::nullopt);
    EXPECT_EQ(ticks_to_utc(std::numeric_limits<int64_t>::max()), std::nullopt);
}

TEST_F(TestLocator, test_fix_of_a_complete_reading)
{
    const Fix fix = to_fix({.latitude = 47.5,
                            .longitude = 8.5,
                            .altitude = 499.6,
                            .speed = 1.5,
                            .heading = 90.0,
                            .ticks = unix_epoch_ticks + 10});

    EXPECT_EQ(fix.mode, Fix::Mode::fix_3d);
    EXPECT_EQ(fix.utc, Timestamp(1000));
    EXPECT_EQ(fix.latitude, 47.5);
    EXPECT_EQ(fix.longitude, 8.5);
    EXPECT_EQ(fix.altitude, 499.6);
    EXPECT_EQ(fix.speed, 1.5);
    EXPECT_EQ(fix.course, 90.0);
    EXPECT_FALSE(fix.pdop.has_value());
    EXPECT_FALSE(fix.hdop.has_value());
    EXPECT_FALSE(fix.vdop.has_value());
    EXPECT_FALSE(fix.satellites_used.has_value());
    EXPECT_FALSE(fix.satellites_in_view.has_value());
}

TEST_F(TestLocator, test_fix_of_a_reading_without_the_optional_values)
{
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();

    const Fix fix = to_fix(
        {.latitude = 47.5, .longitude = 8.5, .altitude = nan, .speed = std::nullopt, .heading = nan});

    EXPECT_EQ(fix.mode, Fix::Mode::fix_2d);
    EXPECT_FALSE(fix.utc.has_value());
    EXPECT_FALSE(fix.altitude.has_value());
    EXPECT_FALSE(fix.speed.has_value());
    EXPECT_FALSE(fix.course.has_value());
}

TEST_F(TestLocator, test_fix_of_a_reading_without_position)
{
    const Fix fix = to_fix({.latitude = std::numeric_limits<double>::quiet_NaN(),
                            .longitude = 8.5,
                            .altitude = 1.0,
                            .speed = 1.0,
                            .heading = 1.0});

    EXPECT_EQ(fix.mode, Fix::Mode::none);
    EXPECT_FALSE(fix.latitude.has_value());
    EXPECT_FALSE(fix.longitude.has_value());
    EXPECT_FALSE(fix.altitude.has_value());
}

} // namespace test
