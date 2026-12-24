#include <string>

#include <gtest/gtest.h>

#include <sihd/core/Core.hpp>
#include <sihd/sys/DevSerial.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>

namespace test
{
using namespace sihd::core;
using namespace sihd::sys;
using namespace sihd::util;

class TestDevSerial: public ::testing::Test
{
    protected:
        TestDevSerial() { LoggerManager::stream(); }

        virtual ~TestDevSerial() { LoggerManager::clear_loggers(); }

        virtual void SetUp() { _dev = _core.add_child<DevSerial>("serial"); }

        virtual void TearDown() {}

        const std::string _missing_path = build::is_windows ? "COM250" : "/dev/sihd_no_such_port";
        Core _core;
        DevSerial *_dev = nullptr;
};

TEST_F(TestDevSerial, test_start_without_device)
{
    ASSERT_TRUE(_core.init());
    Channel *connected = _dev->find_channel("connected").value_or(nullptr);
    ASSERT_NE(connected, nullptr);

    EXPECT_FALSE(_dev->start());

    EXPECT_FALSE(_dev->is_running());
    EXPECT_EQ(connected->read<bool>(0), false);
}

TEST_F(TestDevSerial, test_start_with_a_missing_port)
{
    ASSERT_TRUE(_dev->set_device(_missing_path));
    ASSERT_TRUE(_core.init());
    Channel *connected = _dev->find_channel("connected").value_or(nullptr);
    ASSERT_NE(connected, nullptr);

    EXPECT_FALSE(_dev->start());
    EXPECT_FALSE(_dev->start());

    EXPECT_FALSE(_dev->is_running());
    EXPECT_EQ(connected->read<bool>(0), false);
}

TEST_F(TestDevSerial, test_conf)
{
    EXPECT_TRUE(_dev->set_conf_str("device", _missing_path).has_value());
    EXPECT_TRUE(_dev->set_conf_int("baud_rate", 9600).has_value());
    EXPECT_TRUE(_dev->set_conf_int("data_bits", 7).has_value());
    EXPECT_TRUE(_dev->set_conf_str("parity", "even").has_value());
    EXPECT_TRUE(_dev->set_conf_str("stop_bits", "two").has_value());
    EXPECT_TRUE(_dev->set_conf_str("flow_control", "hardware").has_value());
    EXPECT_TRUE(_dev->set_conf_int("poll_timeout", 1).has_value());
    EXPECT_TRUE(_dev->set_conf_int("write_timeout", 1).has_value());
    EXPECT_TRUE(_dev->set_conf_int("buffer_capacity", 16).has_value());
}

TEST_F(TestDevSerial, test_refused_conf)
{
    EXPECT_FALSE(_dev->set_device(""));
    EXPECT_FALSE(_dev->set_baud_rate(0));
    EXPECT_FALSE(_dev->set_baud_rate(-9600));
    EXPECT_FALSE(_dev->set_data_bits(4));
    EXPECT_FALSE(_dev->set_data_bits(9));

    EXPECT_FALSE(_dev->set_parity("mark"));
    EXPECT_FALSE(_dev->set_stop_bits("1.5"));
    EXPECT_FALSE(_dev->set_flow_control("rts"));

    EXPECT_FALSE(_dev->set_poll_timeout(0));
    EXPECT_FALSE(_dev->set_poll_timeout(-1));
    EXPECT_FALSE(_dev->set_write_timeout(0));
    EXPECT_FALSE(_dev->set_write_timeout(-1));
    EXPECT_FALSE(_dev->set_buffer_capacity(0));
    EXPECT_FALSE(_dev->set_buffer_capacity(-1));

    auto refused = _dev->set_conf_str("parity", "mark");
    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error().code, ErrorCode::invalid_argument);
}

} // namespace test
