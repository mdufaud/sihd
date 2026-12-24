#include <gtest/gtest.h>

#include <sihd/core/Core.hpp>
#include <sihd/gps/DevLocator.hpp>
#include <sihd/util/Clocks.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/time.hpp>

#include "dev_test_helpers.hpp"

namespace test
{
using namespace sihd::core;
using namespace sihd::gps;
using namespace sihd::util;

class TestDevLocator: public ::testing::Test
{
    protected:
        TestDevLocator() { LoggerManager::stream(); }

        virtual ~TestDevLocator() { LoggerManager::clear_loggers(); }

        virtual void SetUp() { _dev = _core.add_child<DevLocator>("locator"); }

        virtual void TearDown() {}

        Core _core;
        DevLocator *_dev = nullptr;
};

TEST_F(TestDevLocator, test_ports)
{
    ASSERT_TRUE(_core.init());

    for (const char *name : {"position", "motion", "dop", "mode", "satellites", "utc"})
        EXPECT_TRUE(_dev->find_channel(name).has_value()) << name;
    EXPECT_FALSE(_dev->find_channel("rx").has_value());
}

TEST_F(TestDevLocator, test_conf)
{
    EXPECT_TRUE(_dev->set_conf_int("report_interval", 500).has_value());
    EXPECT_TRUE(_dev->set_conf("high_accuracy", true).has_value());
    EXPECT_TRUE(_dev->set_report_interval(0));
    EXPECT_FALSE(_dev->set_report_interval(-1));
}

TEST_F(TestDevLocator, test_start_fails_without_location_service_and_again)
{
    if (may_have_location_service())
        GTEST_SKIP() << "windows may have a location service";

    ASSERT_TRUE(_core.init());

    EXPECT_FALSE(_dev->start());
    EXPECT_FALSE(_dev->is_running());
    EXPECT_FALSE(_dev->start());
    EXPECT_FALSE(_dev->is_running());
}

TEST_F(TestDevLocator, test_start_refused_at_once_off_windows)
{
    if constexpr (Locator::supported)
        GTEST_SKIP() << "the start waits for the location service";

    ASSERT_TRUE(_core.init());
    const SteadyClock clock;
    const Timestamp before = clock.now();

    EXPECT_FALSE(_dev->start());
    EXPECT_FALSE(_dev->start());

    EXPECT_LT(Duration(clock.now() - before), Duration(time::seconds(1)));
    EXPECT_FALSE(_dev->is_running());
    EXPECT_TRUE(_dev->set_report_interval(500));
}

} // namespace test
