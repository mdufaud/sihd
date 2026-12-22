#include <fcntl.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>
#include <utility>

#include <gtest/gtest.h>

#include <sihd/sys/Poll.hpp>
#include <sihd/sys/SerialPort.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Timestamp.hpp>
#include <sihd/util/build.hpp>

#if !defined(__SIHD_EMSCRIPTEN__)
# include <asm/ioctls.h>
# include <asm/termbits.h>
#endif

namespace test
{
using namespace sihd::util;
using namespace sihd::sys;
using namespace std::chrono_literals;
using namespace std::string_literals;

// the port is the slave side of a pseudo terminal, the test plays the device behind the master side
class TestSerialPortLinux: public ::testing::Test
{
    protected:
        TestSerialPortLinux() { LoggerManager::stream(); }

        virtual ~TestSerialPortLinux() { LoggerManager::clear_loggers(); }

        virtual void SetUp()
        {
            if constexpr (!SerialPort::supported)
                GTEST_SKIP() << "serial ports not supported on this platform";
            _device_fd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
            ASSERT_NE(_device_fd, -1);
            ASSERT_EQ(grantpt(_device_fd), 0);
            ASSERT_EQ(unlockpt(_device_fd), 0);
            const char *path = ptsname(_device_fd);
            ASSERT_NE(path, nullptr);
            _path = path;
        }

        virtual void TearDown() { this->unplug(); }

        void unplug()
        {
            if (_device_fd != -1)
                ::close(std::exchange(_device_fd, -1));
        }

        void device_send(const std::string & bytes)
        {
            ASSERT_EQ(::write(_device_fd, bytes.data(), bytes.size()), static_cast<ssize_t>(bytes.size()));
        }

        std::string device_receive()
        {
            std::array<char, 64> buffer {};
            const ssize_t received = ::read(_device_fd, buffer.data(), buffer.size());
            return received > 0 ? std::string(buffer.data(), static_cast<size_t>(received)) : "";
        }

        void open(const SerialPort::Settings & settings = {})
        {
            auto opened = _port.open(_path, settings);
            ASSERT_TRUE(opened.has_value()) << opened.error().message;
            ASSERT_TRUE(_port.is_open());
        }

        std::string read(Duration timeout, size_t size = 64)
        {
            std::string buffer(size, '\0');
            auto received = _port.read(buffer.data(), buffer.size(), timeout);
            EXPECT_TRUE(received.has_value()) << received.error().message;
            buffer.resize(received.value_or(0));
            return buffer;
        }

        ErrorCode read_error(Duration timeout)
        {
            std::array<char, 4> buffer {};
            auto received = _port.read(buffer.data(), buffer.size(), timeout);
            return received.has_value() ? ErrorCode::none : received.error().code;
        }

        int _device_fd = -1;
        std::string _path;
        SerialPort _port;
};

TEST_F(TestSerialPortLinux, test_raw_bytes_both_ways)
{
    // a terminal would translate, echo or act on: carriage return, line feed, ctrl-c, ctrl-d, xon, xoff, nul, 0xff
    const std::string bytes = "a\r\n\x03\x04\x11\x13\x00\xff"s;
    this->open();

    this->device_send(bytes);
    EXPECT_EQ(this->read(1s), bytes);

    auto written = _port.write(bytes, 1s);
    ASSERT_TRUE(written.has_value()) << written.error().message;
    EXPECT_EQ(*written, bytes.size());
    EXPECT_TRUE(_port.drain().has_value());
    EXPECT_EQ(this->device_receive(), bytes);
}

#if !defined(__SIHD_EMSCRIPTEN__)

class TestSerialPortLinuxAttributes: public TestSerialPortLinux
{
    protected:
        termios2 attributes() const
        {
            termios2 current = {};
            auto fd = _port.pollable_fd();
            // the umockdev preload can block in ioctl(-1)
            if (!fd)
            {
                ADD_FAILURE() << fd.error().message;
                return current;
            }
            EXPECT_EQ(::ioctl(*fd, TCGETS2, &current), 0);
            return current;
        }
};

TEST_F(TestSerialPortLinuxAttributes, test_any_baud_rate)
{
    // the first has a termios constant, the second does not
    for (const uint32_t baud_rate : {9600u, 250000u})
    {
        this->open({.baud_rate = baud_rate});

        EXPECT_EQ(this->attributes().c_ospeed, baud_rate);
        EXPECT_EQ(this->attributes().c_ispeed, baud_rate);
        _port.close();
    }
}

TEST_F(TestSerialPortLinuxAttributes, test_stop_bits_and_flow_control)
{
    this->open({.stop_bits = SerialPort::StopBits::two, .flow_control = SerialPort::FlowControl::hardware});
    EXPECT_EQ(this->attributes().c_cflag & (CSTOPB | CRTSCTS), CSTOPB | CRTSCTS);
    EXPECT_EQ(this->attributes().c_iflag & (IXON | IXOFF), 0u);
    _port.close();

    this->open({.flow_control = SerialPort::FlowControl::software});
    EXPECT_EQ(this->attributes().c_cflag & (CSTOPB | CRTSCTS), 0u);
    EXPECT_EQ(this->attributes().c_iflag & (IXON | IXOFF), static_cast<tcflag_t>(IXON | IXOFF));
}

#endif

TEST_F(TestSerialPortLinux, test_refused_settings)
{
    // a pseudo terminal has no parity and always 8 data bits
    auto parity = _port.open(_path, {.parity = SerialPort::Parity::even});
    ASSERT_FALSE(parity.has_value());
    EXPECT_EQ(parity.error().code, ErrorCode::not_supported);

    auto data_bits = _port.open(_path, {.data_bits = 7});
    ASSERT_FALSE(data_bits.has_value());
    EXPECT_EQ(data_bits.error().code, ErrorCode::not_supported);

    EXPECT_FALSE(_port.is_open());
    this->open();
}

TEST_F(TestSerialPortLinux, test_read_timeout)
{
    this->open();

    EXPECT_EQ(this->read_error(Duration(0)), ErrorCode::timeout);

    const Timestamp begin = Timestamp::now();
    EXPECT_EQ(this->read_error(30ms), ErrorCode::timeout);
    EXPECT_GE(Timestamp::now() - begin, Duration(30ms));
}

TEST_F(TestSerialPortLinux, test_read_waits_for_the_device)
{
    this->open();
    std::thread device([this] {
        std::this_thread::sleep_for(20ms);
        this->device_send("late");
    });

    EXPECT_EQ(this->read(Duration(-1)), "late");

    device.join();
}

TEST_F(TestSerialPortLinux, test_read_in_parts)
{
    this->open();
    this->device_send("abcdef");

    EXPECT_EQ(this->read(1s, 4), "abcd");
    EXPECT_EQ(this->read(1s, 4), "ef");
    EXPECT_EQ(this->read(Duration(0), 0), "");
}

TEST_F(TestSerialPortLinux, test_write_timeout)
{
    // more than a pseudo terminal holds: the device never reads
    const std::string bytes(1024 * 1024, 'x');
    this->open();

    auto partial = _port.write(bytes, 30ms);
    ASSERT_TRUE(partial.has_value()) << partial.error().message;
    EXPECT_GT(*partial, 0u);
    EXPECT_LT(*partial, bytes.size());

    auto full = _port.write(bytes, Duration(0));
    ASSERT_FALSE(full.has_value());
    EXPECT_EQ(full.error().code, ErrorCode::timeout);
}

TEST_F(TestSerialPortLinux, test_unplugged)
{
    this->open();
    this->unplug();

    EXPECT_EQ(this->read_error(1s), ErrorCode::closed);
    EXPECT_EQ(_port.write("x"s, 1s).error().code, ErrorCode::closed);
    EXPECT_EQ(_port.drain().error().code, ErrorCode::closed);
}

TEST_F(TestSerialPortLinux, test_discard)
{
    this->open();
    this->device_send("stale");
    auto fd = _port.pollable_fd();
    ASSERT_TRUE(fd.has_value());
    Poll poll(1);
    ASSERT_TRUE(poll.set_read_fd(*fd));
    ASSERT_EQ(poll.poll(1000), 1);

    ASSERT_TRUE(_port.discard().has_value());

    EXPECT_EQ(this->read_error(Duration(0)), ErrorCode::timeout);
}

TEST_F(TestSerialPortLinux, test_port_in_use)
{
    this->open();

    SerialPort second;
    auto busy = second.open(_path, {});
    ASSERT_FALSE(busy.has_value());
    EXPECT_EQ(busy.error().code, ErrorCode::would_block);

    _port.close();
    auto opened = second.open(_path, {});
    EXPECT_TRUE(opened.has_value()) << opened.error().message;
}

TEST_F(TestSerialPortLinux, test_port_held_with_flock)
{
    const int holder_fd = ::open(_path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    ASSERT_NE(holder_fd, -1);
    Defer close_holder([holder_fd] { ::close(holder_fd); });
    ASSERT_EQ(::flock(holder_fd, LOCK_EX | LOCK_NB), 0);
    this->device_send("for the holder\n");

    auto busy = _port.open(_path, {});
    ASSERT_FALSE(busy.has_value());
    EXPECT_EQ(busy.error().code, ErrorCode::would_block);

    // its bytes and its lock are left alone
    std::array<char, 64> buffer {};
    const ssize_t received = ::read(holder_fd, buffer.data(), buffer.size());
    ASSERT_GT(received, 0);
    EXPECT_EQ(std::string(buffer.data(), static_cast<size_t>(received)), "for the holder\n");
    ASSERT_EQ(::flock(holder_fd, LOCK_UN), 0);
    this->open();
}

TEST_F(TestSerialPortLinux, test_open_errors)
{
    auto not_serial = _port.open("/dev/null", {});
    ASSERT_FALSE(not_serial.has_value());
    EXPECT_EQ(not_serial.error().code, ErrorCode::invalid_argument);

    this->open();
    auto again = _port.open(_path, {});
    ASSERT_FALSE(again.has_value());
    EXPECT_EQ(again.error().code, ErrorCode::already_exists);
    EXPECT_TRUE(_port.is_open());
}

TEST_F(TestSerialPortLinux, test_move)
{
    this->open();

    SerialPort moved(std::move(_port));
    EXPECT_FALSE(_port.is_open());
    ASSERT_TRUE(moved.is_open());

    _port = std::move(moved);
    this->device_send("moved");
    EXPECT_EQ(this->read(1s), "moved");
}

} // namespace test
