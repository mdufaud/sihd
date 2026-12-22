#include <array>
#include <string>

#include <gtest/gtest.h>

#include <sihd/sys/SerialPort.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>

namespace test
{
using namespace sihd::util;
using namespace sihd::sys;

class TestSerialPort: public ::testing::Test
{
    protected:
        TestSerialPort() { LoggerManager::stream(); }

        virtual ~TestSerialPort() { LoggerManager::clear_loggers(); }

        virtual void SetUp()
        {
            if constexpr (!SerialPort::supported)
                GTEST_SKIP() << "serial ports not supported on this platform";
        }

        virtual void TearDown() {}

        ErrorCode open_error(const SerialPort::Settings & settings) const
        {
            SerialPort port;
            auto opened = port.open(_missing_path, settings);
            EXPECT_FALSE(port.is_open());
            return opened.has_value() ? ErrorCode::none : opened.error().code;
        }

        const std::string _missing_path = build::is_windows ? "COM250" : "/dev/sihd_no_such_port";
};

TEST_F(TestSerialPort, test_missing_port)
{
    EXPECT_EQ(open_error({}), ErrorCode::not_found);
}

TEST_F(TestSerialPort, test_invalid_settings)
{
    EXPECT_EQ(open_error({.baud_rate = 0}), ErrorCode::invalid_argument);
    EXPECT_EQ(open_error({.data_bits = 4}), ErrorCode::invalid_argument);
    EXPECT_EQ(open_error({.data_bits = 9}), ErrorCode::invalid_argument);
    EXPECT_EQ(open_error({.data_bits = 5, .stop_bits = SerialPort::StopBits::two}), ErrorCode::invalid_argument);

    // valid settings only miss their port
    EXPECT_EQ(open_error({.data_bits = 5}), ErrorCode::not_found);
}

TEST_F(TestSerialPort, test_not_open)
{
    SerialPort port;
    std::array<char, 4> buffer {};
    const std::string bytes = "data";

    EXPECT_FALSE(port.is_open());
    EXPECT_EQ(port.read(buffer.data(), buffer.size(), Duration(0)).error().code, ErrorCode::not_initialized);
    EXPECT_EQ(port.write(bytes, Duration(0)).error().code, ErrorCode::not_initialized);
    EXPECT_EQ(port.drain().error().code, ErrorCode::not_initialized);
    EXPECT_EQ(port.discard().error().code, ErrorCode::not_initialized);
    if constexpr (build::is_windows)
        EXPECT_EQ(port.pollable_fd().error().code, ErrorCode::not_supported);
    else
        EXPECT_EQ(port.pollable_fd().error().code, ErrorCode::not_initialized);

    port.close();
    EXPECT_FALSE(port.is_open());
}

} // namespace test
