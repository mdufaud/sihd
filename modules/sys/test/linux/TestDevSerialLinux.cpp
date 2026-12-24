#include <sys/ioctl.h>

#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include <sihd/core/ChannelWaiter.hpp>
#include <sihd/core/Core.hpp>
#include <sihd/sys/DevSerial.hpp>
#include <sihd/sys/SerialPort.hpp>
#include <sihd/util/Array.hpp>
#include <sihd/util/Handler.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Waitable.hpp>

#include "pty_device.hpp"

#if !defined(__SIHD_EMSCRIPTEN__)
# include <asm/ioctls.h>
# include <asm/termbits.h>
#endif

namespace test
{
using namespace sihd::core;
using namespace sihd::sys;
using namespace sihd::util;
using namespace std::chrono_literals;
using namespace std::string_literals;

class TestDevSerialLinux: public ::testing::Test
{
    protected:
        TestDevSerialLinux() { LoggerManager::stream(); }

        virtual ~TestDevSerialLinux() { LoggerManager::clear_loggers(); }

        virtual void SetUp()
        {
            if constexpr (!SerialPort::supported)
                GTEST_SKIP() << "serial ports not supported on this platform";
            _device.plug();
            _dev = _core.add_child<DevSerial>("serial");
            ASSERT_TRUE(_dev->set_device(_device.path()));
            ASSERT_TRUE(_dev->set_poll_timeout(5));
        }

        virtual void TearDown() {}

        void init()
        {
            ASSERT_TRUE(_core.init());
            _rx = _dev->find_channel("rx").value_or(nullptr);
            _tx = _dev->find_channel("tx").value_or(nullptr);
            _connected = _dev->find_channel("connected").value_or(nullptr);
            ASSERT_NE(_rx, nullptr);
            ASSERT_NE(_tx, nullptr);
            ASSERT_NE(_connected, nullptr);
        }

        std::string rx_bytes() const
        {
            // a copy: the reader thread may be writing the channel
            ArrByte bytes;
            EXPECT_TRUE(_rx->copy_resized_to(bytes));
            return std::string(reinterpret_cast<const char *>(bytes.buf()), bytes.size());
        }

        bool send_tx(const std::string & bytes) { return _tx->write(ArrByteView(bytes.data(), bytes.size())); }

        void collect(Channel *channel) { channel->add_observer(&_collector); }

        std::string collected(size_t size)
        {
            _waitable.wait_for(Duration(5s), [this, size] { return _collected.size() >= size; });
            auto lock = _waitable.guard();
            return _collected;
        }

#if !defined(__SIHD_EMSCRIPTEN__)
        termios2 attributes() const
        {
            termios2 current = {};
            EXPECT_EQ(::ioctl(_device.fd(), TCGETS2, &current), 0);
            return current;
        }
#endif

        // outlive the core: the reader thread notifies until it is stopped
        Waitable _waitable;
        std::string _collected;
        Handler<Channel *> _collector {[this](Channel *channel) {
            ArrByte bytes;
            EXPECT_TRUE(channel->copy_resized_to(bytes));
            {
                auto lock = _waitable.guard();
                _collected.append(reinterpret_cast<const char *>(bytes.buf()), bytes.size());
            }
            _waitable.notify_all();
        }};

        PtyDevice _device;
        Core _core;
        DevSerial *_dev = nullptr;
        Channel *_rx = nullptr;
        Channel *_tx = nullptr;
        Channel *_connected = nullptr;
};

TEST_F(TestDevSerialLinux, test_bytes_both_ways)
{
    // a terminal would translate, echo or act on: carriage return, line feed, ctrl-c, ctrl-d, xon, xoff, nul, 0xff
    const std::string bytes = "a\r\n\x03\x04\x11\x13\x00\xff"s;
    this->init();
    ASSERT_TRUE(_core.start());
    EXPECT_TRUE(_dev->is_running());
    EXPECT_EQ(_connected->read<bool>(0), true);
    ChannelWaiter rx_waiter(_rx);

    _device.send(bytes);
    ASSERT_TRUE(rx_waiter.prev_wait_for(5s));
    EXPECT_EQ(this->rx_bytes(), bytes);

    ASSERT_TRUE(this->send_tx(bytes));
    EXPECT_EQ(_device.receive_exactly(bytes.size()), bytes);

    ASSERT_TRUE(_core.stop());
    EXPECT_FALSE(_dev->is_running());
    EXPECT_EQ(_connected->read<bool>(0), false);
}

TEST_F(TestDevSerialLinux, test_same_payload_twice)
{
    this->init();
    ASSERT_TRUE(_core.start());
    ChannelWaiter rx_waiter(_rx);

    _device.send("same");
    ASSERT_TRUE(rx_waiter.prev_wait_for(5s));
    EXPECT_EQ(this->rx_bytes(), "same");
    _device.send("same");
    ASSERT_TRUE(rx_waiter.prev_wait_for(5s));
    EXPECT_EQ(this->rx_bytes(), "same");

    ASSERT_TRUE(this->send_tx("twice"));
    ASSERT_TRUE(this->send_tx("twice"));
    EXPECT_EQ(_device.receive_exactly(10), "twicetwice");

    ASSERT_TRUE(_core.stop());
}

TEST_F(TestDevSerialLinux, test_unplugged_then_restarted)
{
    this->init();
    ASSERT_TRUE(_core.start());
    ChannelWaiter connected_waiter(_connected);

    _device.unplug();
    ASSERT_TRUE(connected_waiter.prev_wait_for(5s));
    EXPECT_EQ(_connected->read<bool>(0), false);
    // the port is still open: the write fails and is only logged
    EXPECT_TRUE(this->send_tx("lost"));
    ASSERT_TRUE(_dev->stop());

    PtyDevice replugged;
    replugged.plug();
    ASSERT_TRUE(_dev->set_device(replugged.path()));
    ASSERT_TRUE(_dev->start());
    EXPECT_EQ(_connected->read<bool>(0), true);
    ChannelWaiter rx_waiter(_rx);

    replugged.send("back");
    ASSERT_TRUE(rx_waiter.prev_wait_for(5s));
    EXPECT_EQ(this->rx_bytes(), "back");

    ASSERT_TRUE(_dev->stop());
}

TEST_F(TestDevSerialLinux, test_stop_while_nothing_arrives)
{
    this->init();
    ASSERT_TRUE(_core.start());

    ASSERT_TRUE(_dev->stop());
    EXPECT_FALSE(_dev->is_running());
    EXPECT_EQ(_connected->read<bool>(0), false);

    SerialPort port;
    auto opened = port.open(_device.path(), {});
    EXPECT_TRUE(opened.has_value()) << opened.error().message;
}

TEST_F(TestDevSerialLinux, test_start_after_a_failed_start)
{
    SerialPort holder;
    ASSERT_TRUE(holder.open(_device.path(), {}).has_value());
    this->init();

    EXPECT_FALSE(_dev->start());
    EXPECT_EQ(_connected->read<bool>(0), false);

    holder.close();
    ASSERT_TRUE(_dev->start());
    EXPECT_EQ(_connected->read<bool>(0), true);
    ASSERT_TRUE(_dev->stop());
}

TEST_F(TestDevSerialLinux, test_write_to_a_device_that_never_reads)
{
    // more than a pseudo terminal holds
    const std::string bytes(1024 * 1024, 'x');
    ASSERT_TRUE(_dev->set_buffer_capacity(static_cast<int>(bytes.size())));
    ASSERT_TRUE(_dev->set_write_timeout(20));
    this->init();
    ASSERT_TRUE(_core.start());

    // returns once the write timeout elapsed
    EXPECT_TRUE(this->send_tx(bytes));

    ASSERT_TRUE(_dev->stop());
}

TEST_F(TestDevSerialLinux, test_buffer_capacity_raised_after_init)
{
    const std::string bytes = "0123456789abcdefghijklmnopqrstuvwxyzABCD";
    ASSERT_TRUE(_dev->set_buffer_capacity(16));
    this->init();
    ASSERT_TRUE(_dev->set_buffer_capacity(64));
    this->collect(_rx);
    ASSERT_TRUE(_core.start());

    _device.send(bytes);

    EXPECT_EQ(this->collected(bytes.size()), bytes);
    ASSERT_TRUE(_core.stop());
}

TEST_F(TestDevSerialLinux, test_rx_linked_to_a_channel_smaller_than_the_buffer_capacity)
{
    const std::string bytes = "0123456789abcdefghijklmnopqrstuvwxyzABCD";
    ASSERT_NE(_core.add_channel_resizable("small", Type::TYPE_BYTE, 1, 16), nullptr);
    ASSERT_TRUE(_dev->add_link("rx", "..small"));
    // the link asks for the capacity of init: a smaller channel is only met by raising it afterwards
    ASSERT_TRUE(_dev->set_buffer_capacity(16));
    ASSERT_TRUE(_core.init());
    ASSERT_TRUE(_dev->set_buffer_capacity(64));
    this->collect(_core.find_channel("small").value());
    ASSERT_TRUE(_core.start());

    _device.send(bytes);

    EXPECT_EQ(this->collected(bytes.size()), bytes);
    ASSERT_TRUE(_core.stop());
}

TEST_F(TestDevSerialLinux, test_setters_while_running_throw)
{
    this->init();
    ASSERT_TRUE(_core.start());

    EXPECT_THROW(_dev->set_device(_device.path()), std::logic_error);
    EXPECT_THROW(_dev->set_baud_rate(9600), std::logic_error);
    EXPECT_THROW(_dev->set_data_bits(8), std::logic_error);
    EXPECT_THROW(_dev->set_parity("none"), std::logic_error);
    EXPECT_THROW(_dev->set_stop_bits("one"), std::logic_error);
    EXPECT_THROW(_dev->set_flow_control("none"), std::logic_error);
    EXPECT_THROW(_dev->set_poll_timeout(5), std::logic_error);
    EXPECT_THROW(_dev->set_buffer_capacity(64), std::logic_error);
    EXPECT_THROW((void)_dev->set_conf_int("baud_rate", 9600), std::logic_error);
    EXPECT_TRUE(_dev->set_write_timeout(100));

    ASSERT_TRUE(_core.stop());
    EXPECT_TRUE(_dev->set_baud_rate(9600));
}

TEST_F(TestDevSerialLinux, test_write_timeout_changed_while_writing)
{
    this->init();
    ASSERT_TRUE(_core.start());

    std::thread setter([this] {
        for (int milliseconds = 1000; milliseconds < 1100; ++milliseconds)
            EXPECT_TRUE(_dev->set_write_timeout(milliseconds));
    });
    for (int i = 0; i < 100; ++i)
        EXPECT_TRUE(this->send_tx("x"));
    setter.join();

    EXPECT_EQ(_device.receive_exactly(100), std::string(100, 'x'));
    ASSERT_TRUE(_core.stop());
}

#if !defined(__SIHD_EMSCRIPTEN__)

// a pseudo terminal keeps the baud rate, the stop bits and the flow control

TEST_F(TestDevSerialLinux, test_line_settings_reach_the_port)
{
    ASSERT_TRUE(_dev->set_conf_int("baud_rate", 9600).has_value());
    ASSERT_TRUE(_dev->set_conf_int("data_bits", 8).has_value());
    ASSERT_TRUE(_dev->set_conf_str("parity", "none").has_value());
    ASSERT_TRUE(_dev->set_conf_str("stop_bits", "two").has_value());
    ASSERT_TRUE(_dev->set_conf_str("flow_control", "software").has_value());
    this->init();
    ASSERT_TRUE(_core.start());

    const termios2 current = this->attributes();
    EXPECT_EQ(current.c_ispeed, 9600u);
    EXPECT_EQ(current.c_ospeed, 9600u);
    EXPECT_EQ(current.c_cflag & (CSIZE | PARENB | CSTOPB | CRTSCTS), static_cast<tcflag_t>(CS8 | CSTOPB));
    EXPECT_EQ(current.c_iflag & (IXON | IXOFF), static_cast<tcflag_t>(IXON | IXOFF));

    ASSERT_TRUE(_core.stop());
}

TEST_F(TestDevSerialLinux, test_hardware_flow_control_reaches_the_port)
{
    ASSERT_TRUE(_dev->set_conf_str("stop_bits", "one").has_value());
    ASSERT_TRUE(_dev->set_conf_str("flow_control", "hardware").has_value());
    this->init();
    ASSERT_TRUE(_core.start());

    const termios2 current = this->attributes();
    EXPECT_EQ(current.c_cflag & (CSTOPB | CRTSCTS), static_cast<tcflag_t>(CRTSCTS));
    EXPECT_EQ(current.c_iflag & (IXON | IXOFF), 0u);

    ASSERT_TRUE(_core.stop());
}

#endif

TEST_F(TestDevSerialLinux, test_start_fails_on_a_refused_setting)
{
    // a pseudo terminal has no parity and always 8 data bits
    this->init();
    ASSERT_TRUE(_dev->set_parity("even"));
    EXPECT_FALSE(_dev->start());
    EXPECT_EQ(_connected->read<bool>(0), false);

    ASSERT_TRUE(_dev->set_parity("none"));
    ASSERT_TRUE(_dev->set_data_bits(7));
    EXPECT_FALSE(_dev->start());
    EXPECT_FALSE(_dev->is_running());
    EXPECT_EQ(_connected->read<bool>(0), false);
}

TEST_F(TestDevSerialLinux, test_reset_then_init_and_start_again)
{
    this->init();
    ASSERT_TRUE(_core.start());

    ASSERT_TRUE(_dev->stop());
    ASSERT_TRUE(_dev->reset());
    ASSERT_TRUE(_dev->init());
    _rx = _dev->find_channel("rx").value_or(nullptr);
    ASSERT_NE(_rx, nullptr);
    this->collect(_rx);
    ASSERT_TRUE(_dev->start());
    _device.send("again");

    EXPECT_EQ(this->collected(5), "again");
    ASSERT_TRUE(_core.stop());
}

} // namespace test
