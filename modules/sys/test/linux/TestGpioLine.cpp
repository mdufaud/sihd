#include <cerrno>
#include <chrono>
#include <memory>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include <sihd/sys/Poll.hpp>
#include <sihd/sys/linux/GpioLine.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>

#if !defined(__SIHD_EMSCRIPTEN__)
# include <linux/gpio.h>
#endif

#include "FakeGpioChip.hpp"

namespace test
{
using namespace sihd::util;
using namespace sihd::sys;
using namespace sihd::sys::linux_;
using namespace std::chrono_literals;

class TestGpioLine: public ::testing::Test
{
    protected:
        TestGpioLine() { LoggerManager::stream(); }

        virtual ~TestGpioLine() { LoggerManager::clear_loggers(); }

        virtual void SetUp()
        {
            if constexpr (!GpioLine::supported)
                GTEST_SKIP() << "gpio not supported on this platform";
        }

        // before the fake chip goes
        virtual void TearDown() { _line.close(); }

        const std::string _chip_path {FakeGpioChip::path};
        GpioLine _line;
};

TEST_F(TestGpioLine, test_not_open)
{
    EXPECT_FALSE(_line.is_open());
    EXPECT_EQ(_line.fd(), -1);
    EXPECT_EQ(_line.read().error().code, ErrorCode::not_initialized);
    EXPECT_EQ(_line.write(true).error().code, ErrorCode::not_initialized);
    EXPECT_EQ(_line.wait_edge(Duration(0)).error().code, ErrorCode::not_initialized);
}

TEST_F(TestGpioLine, test_wrong_chip)
{
    EXPECT_EQ(_line.open_input("/dev/sihd_no_such_chip", 0, {}).error().code, ErrorCode::not_found);
    EXPECT_EQ(_line.open_output("/dev/null", 0, {}).error().code, ErrorCode::invalid_argument);
    EXPECT_FALSE(_line.is_open());
}

TEST_F(TestGpioLine, test_invalid_options)
{
    // 31 characters fit, the kernel would cut the next ones
    EXPECT_EQ(_line.open_input("/dev/null", 0, {.consumer = std::string(32, 'c')}).error().code,
              ErrorCode::invalid_argument);
    EXPECT_EQ(_line.open_input("/dev/null", 0, {.debounce = Duration(-1ms)}).error().message,
              "gpio debounce out of range: -1000us");
    // the kernel counts them on 32 bits
    EXPECT_EQ(_line.open_input("/dev/null", 0, {.debounce = Duration(2h)}).error().message,
              "gpio debounce out of range: 7200000000us");
}

#if !defined(__SIHD_EMSCRIPTEN__)

class TestGpioLineFake: public TestGpioLine
{
    protected:
        virtual void SetUp()
        {
            _chip = FakeGpioChip::create();
            if (_chip == nullptr)
                GTEST_SKIP() << "no umockdev to fake a gpio chip";
        }

        ErrorCode open_error(int kernel_error, const GpioLine::InputOptions & options = {})
        {
            _chip->set_error(kernel_error);
            auto opened = _line.open_input(_chip_path, 1, options);
            EXPECT_FALSE(_line.is_open());
            return opened.has_value() ? ErrorCode::none : opened.error().code;
        }

        std::unique_ptr<FakeGpioChip> _chip;
};

TEST_F(TestGpioLineFake, test_input)
{
    constexpr uint64_t expected_flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_ACTIVE_LOW
                                        | GPIO_V2_LINE_FLAG_BIAS_PULL_UP;
    auto opened = _line.open_input(
        _chip_path,
        5,
        {.active_low = true, .bias = GpioLine::Bias::pull_up, .debounce = 10ms, .consumer = "button"});
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    ASSERT_TRUE(_line.is_open());

    const FakeGpioChip::Request request = _chip->last_request();
    EXPECT_EQ(request.offset, 5u);
    EXPECT_EQ(request.flags, expected_flags);
    EXPECT_EQ(request.consumer, "button");
    EXPECT_EQ(request.debounce_us, 10000u);
    EXPECT_EQ(request.output_value, std::nullopt);

    EXPECT_EQ(_line.read(), false);
    _chip->set_value(true);
    EXPECT_EQ(_line.read(), true);

    EXPECT_EQ(_line.write(true).error().code, ErrorCode::invalid_argument);
    EXPECT_EQ(_line.wait_edge(Duration(-1)).error().code, ErrorCode::invalid_argument);
}

TEST_F(TestGpioLineFake, test_output)
{
    constexpr uint64_t expected_flags = GPIO_V2_LINE_FLAG_OUTPUT | GPIO_V2_LINE_FLAG_OPEN_DRAIN;
    auto opened = _line.open_output(_chip_path, 2, {.drive = GpioLine::Drive::open_drain, .active = true});
    ASSERT_TRUE(opened.has_value()) << opened.error().message;

    const FakeGpioChip::Request request = _chip->last_request();
    EXPECT_EQ(request.offset, 2u);
    EXPECT_EQ(request.flags, expected_flags);
    EXPECT_EQ(request.output_value, true);
    EXPECT_EQ(request.debounce_us, std::nullopt);

    EXPECT_EQ(_line.read(), true);
    ASSERT_TRUE(_line.write(false).has_value());
    EXPECT_FALSE(_chip->value());
    EXPECT_EQ(_line.read(), false);
    ASSERT_TRUE(_line.write(true).has_value());
    EXPECT_TRUE(_chip->value());
}

TEST_F(TestGpioLineFake, test_edges)
{
    // GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME, not in the 5.10 kernel headers
    constexpr uint64_t flag_event_clock_realtime = 1ULL << 11;
    constexpr uint64_t expected_flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_EDGE_RISING
                                        | GPIO_V2_LINE_FLAG_EDGE_FALLING | flag_event_clock_realtime;
    // 2026-01-02 03:04:05 utc
    constexpr uint64_t press_ns = 1767323045000000000;
    auto opened = _line.open_input(_chip_path, 1, {.edge = GpioLine::Edge::both});
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    EXPECT_EQ(_chip->last_request().flags, expected_flags);

    EXPECT_EQ(_line.wait_edge(Duration(0)).error().code, ErrorCode::timeout);
    EXPECT_EQ(_line.wait_edge(10ms).error().code, ErrorCode::timeout);

    _chip->send_edge(true, press_ns, 1);
    _chip->send_edge(false, press_ns + 5, 3);

    auto press = _line.wait_edge(1s);
    ASSERT_TRUE(press.has_value()) << press.error().message;
    EXPECT_TRUE(press->rising);
    EXPECT_EQ(press->timestamp.nanoseconds(), static_cast<time::UnixTime>(press_ns));
    EXPECT_EQ(press->sequence, 1u);

    auto release = _line.wait_edge(Duration(-1));
    ASSERT_TRUE(release.has_value()) << release.error().message;
    EXPECT_FALSE(release->rising);
    EXPECT_EQ(release->sequence, 3u);
}

TEST_F(TestGpioLineFake, test_fd_in_poll)
{
    ASSERT_TRUE(_line.open_input(_chip_path, 1, {.edge = GpioLine::Edge::rising}).has_value());
    Poll poll(1);
    ASSERT_TRUE(poll.set_read_fd(_line.fd()));
    EXPECT_EQ(poll.poll(0), 0);

    _chip->send_edge(true, 0, 1);

    EXPECT_EQ(poll.poll(1000), 1);
    EXPECT_TRUE(_line.wait_edge(Duration(0)).has_value());
}

TEST_F(TestGpioLineFake, test_open_errors)
{
    EXPECT_EQ(this->open_error(EBUSY), ErrorCode::would_block);
    // no interrupt behind the line
    EXPECT_EQ(this->open_error(ENXIO, {.edge = GpioLine::Edge::both}), ErrorCode::not_supported);
    // past the last line of the chip
    EXPECT_EQ(this->open_error(EINVAL), ErrorCode::invalid_argument);

    _chip->set_error(0);
    ASSERT_TRUE(_line.open_input(_chip_path, 1, {}).has_value());
    EXPECT_EQ(_line.open_input(_chip_path, 2, {}).error().code, ErrorCode::already_exists);
    EXPECT_EQ(_line.open_output(_chip_path, 2, {}).error().code, ErrorCode::already_exists);
    EXPECT_TRUE(_line.is_open());
    EXPECT_EQ(_chip->last_request().offset, 1u);
}

TEST_F(TestGpioLineFake, test_unplugged)
{
    GpioLine button;
    ASSERT_TRUE(_line.open_output(_chip_path, 1, {}).has_value());
    ASSERT_TRUE(button.open_input(_chip_path, 2, {.edge = GpioLine::Edge::both}).has_value());

    _chip->unplug();

    EXPECT_EQ(_line.read().error().code, ErrorCode::closed);
    EXPECT_EQ(_line.write(true).error().code, ErrorCode::closed);
    auto press = button.wait_edge(1s);
    ASSERT_FALSE(press.has_value());
    EXPECT_EQ(press.error().code, ErrorCode::closed);
}

TEST_F(TestGpioLineFake, test_move)
{
    ASSERT_TRUE(_line.open_output(_chip_path, 1, {}).has_value());

    GpioLine moved(std::move(_line));
    EXPECT_FALSE(_line.is_open());
    ASSERT_TRUE(moved.write(true).has_value());
    EXPECT_TRUE(_chip->value());

    _line = std::move(moved);
    EXPECT_FALSE(moved.is_open());
    EXPECT_EQ(_line.read(), true);
}

#endif

} // namespace test
