#include <sihd/sys/SerialPort.hpp>

#if defined(__SIHD_LINUX__) && !defined(__SIHD_EMSCRIPTEN__)

# include <fcntl.h>
# include <sys/file.h>
# include <sys/ioctl.h>
# include <unistd.h>

# include <algorithm>
# include <array>
# include <cerrno>

# include <sihd/util/Timestamp.hpp>

# include "internal/deadline.hpp"
# include "internal/wait.hpp"
// termios2 takes any speed, <termios.h> would declare conflicting types
# include <asm/ioctls.h>
# include <asm/termbits.h>

#endif

using namespace sihd::util;
using enum sihd::util::ErrorCode;

namespace sihd::sys
{

#if defined(__SIHD_LINUX__) && !defined(__SIHD_EMSCRIPTEN__)

namespace
{

// from 5 data bits to 8
constexpr std::array<tcflag_t, 4> data_bits_flags {CS5, CS6, CS7, CS8};
// what a driver that cannot do it drops without an error
constexpr tcflag_t frame_flags = CSIZE | CSTOPB | PARENB | PARODD | CRTSCTS;
constexpr cc_t xon = 0x11;
constexpr cc_t xoff = 0x13;

termios2 to_attributes(const SerialPort::Settings & settings)
{
    termios2 attributes = {};
    // windows never reads a break as a byte: neither here
    attributes.c_iflag = IGNBRK;
    // CLOCAL: no carrier line needed, BOTHER: the speeds are plain numbers
    attributes.c_cflag = CREAD | CLOCAL | BOTHER | (BOTHER << IBSHIFT);
    attributes.c_cflag |= data_bits_flags[settings.data_bits - 5];
    attributes.c_ispeed = settings.baud_rate;
    attributes.c_ospeed = settings.baud_rate;
    // with VMIN at 0 a quiet port and an unplugged one would both read 0 byte
    attributes.c_cc[VMIN] = 1;

    if (settings.stop_bits == SerialPort::StopBits::two)
        attributes.c_cflag |= CSTOPB;
    if (settings.parity != SerialPort::Parity::none)
        attributes.c_cflag |= PARENB;
    if (settings.parity == SerialPort::Parity::odd)
        attributes.c_cflag |= PARODD;
    if (settings.flow_control == SerialPort::FlowControl::hardware)
        attributes.c_cflag |= CRTSCTS;
    if (settings.flow_control == SerialPort::FlowControl::software)
    {
        attributes.c_iflag |= IXON | IXOFF;
        attributes.c_cc[VSTART] = xon;
        attributes.c_cc[VSTOP] = xoff;
    }
    return attributes;
}

bool is_same_speed(uint32_t applied, uint32_t asked)
{
    // 2 percent apart is what the kernel calls the same speed
    const uint32_t tolerance = asked / 50;
    return std::max(applied, asked) - std::min(applied, asked) <= tolerance;
}

} // namespace

struct SerialPort::Impl
{
        Impl(int fd, const std::string & path): fd(fd), path(path) {}

        ~Impl()
        {
            // it outlives the fd while another one keeps the port open
            if (is_exclusive)
                ::ioctl(fd, TIOCNXCL);
            ::close(fd);
        }

        Impl(const Impl &) = delete;
        Impl & operator=(const Impl &) = delete;

        Error last_error(std::string_view operation) const
        {
            // an unplugged port answers EIO to everything but a read
            if (errno == EIO)
                return Error(closed, "could not {} serial port '{}': unplugged", operation, path);
            return Error::from_errno("could not {} serial port '{}'", operation, path);
        }

        // programs hold a port with flock, TIOCEXCL or both: check and take the two
        Result<void> lock()
        {
            if (::flock(fd, LOCK_EX | LOCK_NB) == -1)
                return std::unexpected(Error::from_errno("could not lock serial port '{}'", path));

            // TIOCEXCL refuses the next open, but not to root
            int held = 0;
            if (::ioctl(fd, TIOCGEXCL, &held) == 0 && held != 0)
                return std::unexpected(Error(would_block, "could not lock serial port '{}': already in use", path));
            if (::ioctl(fd, TIOCEXCL) == -1)
            {
                if (errno == ENOTTY)
                    return std::unexpected(Error(invalid_argument, "'{}' is not a serial port", path));
                return std::unexpected(Error::from_errno("could not lock serial port '{}'", path));
            }
            is_exclusive = true;
            return {};
        }

        Result<void> apply(const Settings & settings)
        {
            const termios2 asked = to_attributes(settings);
            // F: the bytes received at the previous speed are garbage
            if (::ioctl(fd, TCSETSF2, &asked) == -1)
                return std::unexpected(Error::from_errno("could not configure serial port '{}'", path));

            termios2 applied = {};
            if (::ioctl(fd, TCGETS2, &applied) == -1)
                return std::unexpected(Error::from_errno("could not configure serial port '{}'", path));
            if ((applied.c_cflag & frame_flags) != (asked.c_cflag & frame_flags))
            {
                return std::unexpected(
                    Error(not_supported,
                          "serial port '{}' refused its data bits, parity, stop bits or flow control",
                          path));
            }
            if (!is_same_speed(applied.c_ospeed, asked.c_ospeed))
            {
                return std::unexpected(Error(not_supported,
                                             "serial port '{}' cannot run at {} bauds, the nearest is {}",
                                             path,
                                             asked.c_ospeed,
                                             applied.c_ospeed));
            }
            return {};
        }

        int fd;
        std::string path;
        bool is_exclusive = false;
};

Result<void> SerialPort::_open(const std::string & path, const Settings & settings)
{
    // O_NONBLOCK: open would wait for the carrier line
    const int fd = ::open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd == -1)
        return std::unexpected(Error::from_errno("could not open serial port '{}'", path));
    auto impl = std::make_unique<Impl>(fd, path);

    // before the settings: they would change the port of another program
    auto locked = impl->lock();
    SIHD_UNEXPECTED_RETURN(locked);
    auto applied = impl->apply(settings);
    SIHD_UNEXPECTED_RETURN(applied);

    _impl = std::move(impl);
    return {};
}

Result<size_t> SerialPort::read(void *data, size_t size, Duration timeout)
{
    auto checked = this->_check_open();
    SIHD_UNEXPECTED_RETURN(checked);
    if (size == 0)
        return 0;

    const Timestamp begin = internal::steady_now();
    while (true)
    {
        const ssize_t received = ::read(_impl->fd, data, size);
        if (received > 0)
            return static_cast<size_t>(received);
        if (received == 0)
            return std::unexpected(Error(closed, "could not read serial port '{}': unplugged", _impl->path));
        if (errno == EINTR)
            continue;
        if (errno != EAGAIN)
            return std::unexpected(_impl->last_error("read"));

        auto ready = internal::wait_readable(_impl->fd, internal::remaining_time(begin, timeout));
        SIHD_UNEXPECTED_RETURN_CTX(ready, "read of serial port '{}'", _impl->path);
    }
}

Result<size_t> SerialPort::write(ArrByteView data, Duration timeout)
{
    auto checked = this->_check_open();
    SIHD_UNEXPECTED_RETURN(checked);

    const Timestamp begin = internal::steady_now();
    size_t written = 0;
    while (written < data.size())
    {
        const ssize_t sent = ::write(_impl->fd, data.data() + written, data.size() - written);
        if (sent >= 0)
        {
            written += static_cast<size_t>(sent);
            continue;
        }
        if (errno == EINTR)
            continue;
        if (errno != EAGAIN)
            return std::unexpected(_impl->last_error("write"));

        auto ready = internal::wait_writable(_impl->fd, internal::remaining_time(begin, timeout));
        if (!ready && ready.error().code == ErrorCode::timeout && written > 0)
            return written;
        SIHD_UNEXPECTED_RETURN_CTX(ready, "write of serial port '{}'", _impl->path);
    }
    return written;
}

Result<void> SerialPort::drain()
{
    auto checked = this->_check_open();
    SIHD_UNEXPECTED_RETURN(checked);

    // tcdrain: any argument but 0 waits instead of sending a break
    while (::ioctl(_impl->fd, TCSBRK, 1) == -1)
    {
        if (errno != EINTR)
            return std::unexpected(_impl->last_error("drain"));
    }
    return {};
}

Result<void> SerialPort::discard()
{
    auto checked = this->_check_open();
    SIHD_UNEXPECTED_RETURN(checked);
    if (::ioctl(_impl->fd, TCFLSH, TCIOFLUSH) == -1)
        return std::unexpected(_impl->last_error("discard"));
    return {};
}

Result<int> SerialPort::pollable_fd() const
{
    auto checked = this->_check_open();
    SIHD_UNEXPECTED_RETURN(checked);
    return _impl->fd;
}

#else

struct SerialPort::Impl
{
};

Result<void> SerialPort::_open(const std::string &, const Settings &)
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

Result<size_t> SerialPort::read(void *, size_t, Duration)
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

Result<size_t> SerialPort::write(ArrByteView, Duration)
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

Result<void> SerialPort::drain()
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

Result<void> SerialPort::discard()
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

Result<int> SerialPort::pollable_fd() const
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

#endif

SerialPort::SerialPort() = default;

SerialPort::~SerialPort() = default;

SerialPort::SerialPort(SerialPort && other) noexcept = default;

SerialPort & SerialPort::operator=(SerialPort && other) noexcept = default;

void SerialPort::close()
{
    _impl.reset();
}

} // namespace sihd::sys
