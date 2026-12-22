#include <sihd/util/build.hpp>

#if defined(__SIHD_LINUX__)

# include <utility>

# include <sihd/sys/linux/GpioLine.hpp>

# if !defined(__SIHD_EMSCRIPTEN__)
#  include <fcntl.h>
#  include <sys/ioctl.h>
#  include <unistd.h>

#  include <cerrno>
#  include <limits>
#  include <string_view>

#  include <fmt/format.h>

#  include <sihd/util/Defer.hpp>

#  include "internal/wait.hpp"
#  include <linux/gpio.h>
# endif

using enum sihd::util::ErrorCode;
using namespace sihd::util;

namespace sihd::sys::linux_
{

GpioLine::GpioLine(): _fd(-1), _has_edges(false) {}

GpioLine::GpioLine(GpioLine && other):
    _fd(std::exchange(other._fd, -1)),
    _has_edges(other._has_edges),
    _name(std::move(other._name))
{
}

GpioLine & GpioLine::operator=(GpioLine && other)
{
    if (this != &other)
    {
        this->close();
        _fd = std::exchange(other._fd, -1);
        _has_edges = other._has_edges;
        _name = std::move(other._name);
    }
    return *this;
}

GpioLine::~GpioLine()
{
    this->close();
}

bool GpioLine::is_open() const
{
    return _fd != -1;
}

int GpioLine::fd() const
{
    return _fd;
}

# if !defined(__SIHD_EMSCRIPTEN__)

namespace
{

// a request holds one line: its value is the first bit
constexpr uint64_t line_mask = 1;
// GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME, not in the 5.10 kernel headers
constexpr uint64_t flag_event_clock_realtime = 1ULL << 11;

uint64_t to_flags(GpioLine::Bias bias)
{
    switch (bias)
    {
        case GpioLine::Bias::disabled:
            return GPIO_V2_LINE_FLAG_BIAS_DISABLED;
        case GpioLine::Bias::pull_up:
            return GPIO_V2_LINE_FLAG_BIAS_PULL_UP;
        case GpioLine::Bias::pull_down:
            return GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN;
        default:
            return 0;
    }
}

uint64_t to_flags(GpioLine::Edge edge)
{
    switch (edge)
    {
        case GpioLine::Edge::rising:
            return GPIO_V2_LINE_FLAG_EDGE_RISING;
        case GpioLine::Edge::falling:
            return GPIO_V2_LINE_FLAG_EDGE_FALLING;
        case GpioLine::Edge::both:
            return GPIO_V2_LINE_FLAG_EDGE_RISING | GPIO_V2_LINE_FLAG_EDGE_FALLING;
        default:
            return 0;
    }
}

uint64_t to_flags(GpioLine::Drive drive)
{
    switch (drive)
    {
        case GpioLine::Drive::open_drain:
            return GPIO_V2_LINE_FLAG_OPEN_DRAIN;
        case GpioLine::Drive::open_source:
            return GPIO_V2_LINE_FLAG_OPEN_SOURCE;
        default:
            return 0;
    }
}

Error line_error(std::string_view operation, const std::string & name)
{
    // the chip of an unplugged usb adapter
    if (errno == ENODEV)
        return Error(closed, "could not {} {}: unplugged", operation, name);
    return Error::from_errno("could not {} {}", operation, name);
}

Result<int> request_line(const std::string & chip_path,
                         uint32_t offset,
                         uint64_t flags,
                         const gpio_v2_line_attribute *attribute,
                         const std::string & consumer)
{
    gpio_v2_line_request request = {};
    if (consumer.size() >= sizeof(request.consumer))
        return std::unexpected(Error(invalid_argument, "gpio consumer '{}' is too long", consumer));
    consumer.copy(request.consumer, consumer.size());
    request.offsets[0] = offset;
    request.num_lines = 1;
    request.config.flags = flags;
    if (attribute != nullptr)
    {
        request.config.num_attrs = 1;
        request.config.attrs[0] = {.attr = *attribute, .mask = line_mask};
    }

    const int chip_fd = ::open(chip_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (chip_fd == -1)
        return std::unexpected(Error::from_errno("could not open gpio chip '{}'", chip_path));
    Defer close_chip([chip_fd] { ::close(chip_fd); });

    if (::ioctl(chip_fd, GPIO_V2_GET_LINE_IOCTL, &request) == -1)
    {
        if (errno == ENOTTY)
            return std::unexpected(Error(invalid_argument, "'{}' is not a gpio chip", chip_path));
        if (errno == ENXIO)
        {
            return std::unexpected(
                Error(not_supported, "gpio line {} of '{}' cannot detect edges or debounce", offset, chip_path));
        }
        return std::unexpected(Error::from_errno("could not request gpio line {} of '{}'", offset, chip_path));
    }
    return request.fd;
}

} // namespace

Result<void> GpioLine::open_input(const std::string & chip_path, uint32_t offset, const InputOptions & options)
{
    if (this->is_open())
        return std::unexpected(Error(already_exists, "{} is already open", _name));
    const time::UnixTime debounce = options.debounce.microseconds();
    if (options.debounce.get() < 0 || debounce > std::numeric_limits<uint32_t>::max())
        return std::unexpected(Error(invalid_argument, "gpio debounce out of range: {}us", debounce));

    uint64_t flags = GPIO_V2_LINE_FLAG_INPUT | to_flags(options.bias) | to_flags(options.edge);
    if (options.active_low)
        flags |= GPIO_V2_LINE_FLAG_ACTIVE_LOW;
    const bool has_edges = options.edge != Edge::none;
    // the clock of Timestamp, monotonic otherwise
    if (has_edges)
        flags |= flag_event_clock_realtime;
    gpio_v2_line_attribute attribute = {};
    attribute.id = GPIO_V2_LINE_ATTR_ID_DEBOUNCE;
    attribute.debounce_period_us = static_cast<uint32_t>(debounce);

    auto fd = request_line(chip_path, offset, flags, debounce > 0 ? &attribute : nullptr, options.consumer);
    SIHD_UNEXPECTED_RETURN(fd);
    this->_hold(*fd, has_edges, chip_path, offset);
    return {};
}

Result<void> GpioLine::open_output(const std::string & chip_path, uint32_t offset, const OutputOptions & options)
{
    if (this->is_open())
        return std::unexpected(Error(already_exists, "{} is already open", _name));

    uint64_t flags = GPIO_V2_LINE_FLAG_OUTPUT | to_flags(options.drive);
    if (options.active_low)
        flags |= GPIO_V2_LINE_FLAG_ACTIVE_LOW;
    gpio_v2_line_attribute attribute = {};
    attribute.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
    attribute.values = options.active ? line_mask : 0;

    auto fd = request_line(chip_path, offset, flags, &attribute, options.consumer);
    SIHD_UNEXPECTED_RETURN(fd);
    this->_hold(*fd, false, chip_path, offset);
    return {};
}

void GpioLine::_hold(int fd, bool has_edges, const std::string & chip_path, uint32_t offset)
{
    _fd = fd;
    _has_edges = has_edges;
    _name = fmt::format("gpio line {} of '{}'", offset, chip_path);
}

Result<void> GpioLine::_check_open() const
{
    if (_fd == -1)
        return std::unexpected(Error(not_initialized, "gpio line is not open"));
    return {};
}

void GpioLine::close()
{
    if (_fd != -1)
    {
        ::close(_fd);
        _fd = -1;
    }
}

Result<bool> GpioLine::read()
{
    auto checked = this->_check_open();
    SIHD_UNEXPECTED_RETURN(checked);

    gpio_v2_line_values values = {.bits = 0, .mask = line_mask};
    if (::ioctl(_fd, GPIO_V2_LINE_GET_VALUES_IOCTL, &values) == -1)
        return std::unexpected(line_error("read", _name));
    return (values.bits & line_mask) != 0;
}

Result<void> GpioLine::write(bool active)
{
    auto checked = this->_check_open();
    SIHD_UNEXPECTED_RETURN(checked);

    gpio_v2_line_values values = {.bits = active ? line_mask : 0, .mask = line_mask};
    if (::ioctl(_fd, GPIO_V2_LINE_SET_VALUES_IOCTL, &values) == -1)
    {
        // the kernel says EPERM, no right would help
        if (errno == EPERM)
            return std::unexpected(Error(invalid_argument, "could not write {}: it is an input", _name));
        return std::unexpected(line_error("write", _name));
    }
    return {};
}

Result<GpioLine::Event> GpioLine::wait_edge(Duration timeout)
{
    auto checked = this->_check_open();
    SIHD_UNEXPECTED_RETURN(checked);
    if (!_has_edges)
        return std::unexpected(Error(invalid_argument, "{} was opened without edge", _name));

    auto ready = internal::wait_readable(_fd, timeout);
    SIHD_UNEXPECTED_RETURN_CTX(ready, "edge of {}", _name);

    gpio_v2_line_event event = {};
    ssize_t received = 0;
    while ((received = ::read(_fd, &event, sizeof(event))) == -1)
    {
        if (errno != EINTR)
            return std::unexpected(line_error("read an edge of", _name));
    }
    if (received != sizeof(event))
        return std::unexpected(Error(closed, "could not read an edge of {}: unplugged", _name));
    return Event {
        .rising = event.id == GPIO_V2_LINE_EVENT_RISING_EDGE,
        .timestamp = Timestamp(static_cast<time::UnixTime>(event.timestamp_ns)),
        .sequence = event.line_seqno,
    };
}

# else

Result<void> GpioLine::open_input(const std::string &, uint32_t, const InputOptions &)
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

Result<void> GpioLine::open_output(const std::string &, uint32_t, const OutputOptions &)
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

void GpioLine::close() {}

Result<bool> GpioLine::read()
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

Result<void> GpioLine::write(bool)
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

Result<GpioLine::Event> GpioLine::wait_edge(Duration)
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

# endif

} // namespace sihd::sys::linux_

#endif
