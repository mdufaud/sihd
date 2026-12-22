#include "FakeGpioChip.hpp"

#if __has_include(<umockdev.h>)

# include <fcntl.h>
# include <signal.h>
# include <sys/ioctl.h>
# include <sys/socket.h>
# include <umockdev.h>
# include <unistd.h>

# include <array>
# include <cerrno>
# include <mutex>
# include <utility>

# include <sihd/util/Defer.hpp>

# include "umockdev_testbed.hpp"
# include <linux/gpio.h>

namespace test
{
using namespace sihd::util;

namespace
{

constexpr uint64_t edge_flags = GPIO_V2_LINE_FLAG_EDGE_RISING | GPIO_V2_LINE_FLAG_EDGE_FALLING;

constexpr const char *device_record = "P: /devices/platform/gpiochip0\n"
                                      "N: gpiochip0\n"
                                      "E: SUBSYSTEM=gpio\n"
                                      "E: DEVNAME=/dev/gpiochip0\n";

} // namespace

struct FakeGpioChip::Impl
{
        UMockdevTestbed *testbed = nullptr;
        UMockdevIoctlBase *handler = nullptr;
        mutable std::mutex mutex;
        Request request;
        int error = 0;
        bool active = false;
        // the other end of the fd of a line with edges
        int events_fd = -1;

        ~Impl()
        {
            if (events_fd != -1)
                ::close(events_fd);
            if (handler != nullptr)
                g_object_unref(handler);
            if (testbed != nullptr)
                g_object_unref(testbed);
        }

        // umockdev answers the ioctls of its nodes only, and cannot make them wait: a line with edges is a socket
        int open_line()
        {
            if ((request.flags & edge_flags) == 0)
                return ::open(path.data(), O_RDWR | O_CLOEXEC);

            std::array<int, 2> sockets {-1, -1};
            if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets.data()) == -1)
                return -1;
            if (events_fd != -1)
                ::close(events_fd);
            events_fd = sockets[1];
            return sockets[0];
        }

        bool fail(UMockdevIoctlClient *client) const
        {
            std::lock_guard lock(mutex);
            if (error != 0)
                umockdev_ioctl_client_complete(client, -1, error);
            return error != 0;
        }

        void request_line(UMockdevIoctlClient *client, UMockdevIoctlData *arg)
        {
            g_autoptr(UMockdevIoctlData)
                data = umockdev_ioctl_data_resolve(arg, 0, sizeof(gpio_v2_line_request), nullptr);
            auto *asked = reinterpret_cast<gpio_v2_line_request *>(data->data);
            std::lock_guard lock(mutex);
            request = Request {.offset = asked->offsets[0], .flags = asked->config.flags, .consumer = asked->consumer};
            for (uint32_t i = 0; i < asked->config.num_attrs; ++i)
            {
                const gpio_v2_line_attribute & attribute = asked->config.attrs[i].attr;
                if (attribute.id == GPIO_V2_LINE_ATTR_ID_DEBOUNCE)
                    request.debounce_us = attribute.debounce_period_us;
                if (attribute.id == GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES)
                    request.output_value = (attribute.values & 1) != 0;
            }
            active = request.output_value.value_or(active);

            asked->fd = this->open_line();
            umockdev_ioctl_client_complete(client, 0, 0);
        }

        void get_values(UMockdevIoctlClient *client, UMockdevIoctlData *arg) const
        {
            g_autoptr(UMockdevIoctlData)
                data = umockdev_ioctl_data_resolve(arg, 0, sizeof(gpio_v2_line_values), nullptr);
            auto *values = reinterpret_cast<gpio_v2_line_values *>(data->data);
            std::lock_guard lock(mutex);
            values->bits = active ? values->mask : 0;
            umockdev_ioctl_client_complete(client, 0, 0);
        }

        void set_values(UMockdevIoctlClient *client, UMockdevIoctlData *arg)
        {
            g_autoptr(UMockdevIoctlData)
                data = umockdev_ioctl_data_resolve(arg, 0, sizeof(gpio_v2_line_values), nullptr);
            const auto *values = reinterpret_cast<const gpio_v2_line_values *>(data->data);
            std::lock_guard lock(mutex);
            const bool is_output = (request.flags & GPIO_V2_LINE_FLAG_OUTPUT) != 0;
            if (is_output)
                active = (values->bits & values->mask) != 0;
            umockdev_ioctl_client_complete(client, is_output ? 0 : -1, is_output ? 0 : EPERM);
        }

        // umockdev calls it from its worker thread
        static gboolean on_ioctl(UMockdevIoctlBase *, UMockdevIoctlClient *client, gpointer data)
        {
            auto *self = static_cast<Impl *>(data);
            UMockdevIoctlData *arg = umockdev_ioctl_client_get_arg(client);
            if (self->fail(client))
                return TRUE;
            switch (umockdev_ioctl_client_get_request(client))
            {
                case GPIO_V2_GET_LINE_IOCTL:
                    self->request_line(client, arg);
                    return TRUE;
                case GPIO_V2_LINE_GET_VALUES_IOCTL:
                    self->get_values(client, arg);
                    return TRUE;
                case GPIO_V2_LINE_SET_VALUES_IOCTL:
                    self->set_values(client, arg);
                    return TRUE;
                default:
                    return FALSE;
            }
        }
};

FakeGpioChip::FakeGpioChip(std::unique_ptr<Impl> impl): _impl(std::move(impl)) {}

FakeGpioChip::~FakeGpioChip() = default;

std::unique_ptr<FakeGpioChip> FakeGpioChip::create()
{
    // the threads umockdev starts here never end: they would take the signals other tests wait for
    sigset_t all;
    sigset_t previous;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &previous);
    Defer restore_signals([&previous] { pthread_sigmask(SIG_SETMASK, &previous, nullptr); });

    auto impl = std::make_unique<Impl>();
    impl->testbed = make_testbed();
    if (impl->testbed == nullptr)
        return nullptr;

    if (!umockdev_testbed_add_from_string(impl->testbed, device_record, nullptr))
        return nullptr;
    impl->handler = umockdev_ioctl_base_new();
    g_signal_connect(impl->handler, "handle-ioctl", G_CALLBACK(&Impl::on_ioctl), impl.get());
    if (!umockdev_testbed_attach_ioctl(impl->testbed, path.data(), impl->handler, nullptr))
        return nullptr;
    return std::unique_ptr<FakeGpioChip>(new FakeGpioChip(std::move(impl)));
}

FakeGpioChip::Request FakeGpioChip::last_request() const
{
    std::lock_guard lock(_impl->mutex);
    return _impl->request;
}

void FakeGpioChip::set_error(int error)
{
    std::lock_guard lock(_impl->mutex);
    _impl->error = error;
}

void FakeGpioChip::unplug()
{
    std::lock_guard lock(_impl->mutex);
    _impl->error = ENODEV;
    // a line with edges hangs up
    if (_impl->events_fd != -1)
        ::close(std::exchange(_impl->events_fd, -1));
}

void FakeGpioChip::set_value(bool active)
{
    std::lock_guard lock(_impl->mutex);
    _impl->active = active;
}

bool FakeGpioChip::value() const
{
    std::lock_guard lock(_impl->mutex);
    return _impl->active;
}

void FakeGpioChip::send_edge(bool rising, uint64_t timestamp_ns, uint32_t sequence)
{
    gpio_v2_line_event event = {};
    event.id = rising ? GPIO_V2_LINE_EVENT_RISING_EDGE : GPIO_V2_LINE_EVENT_FALLING_EDGE;
    event.timestamp_ns = timestamp_ns;
    event.line_seqno = sequence;
    std::lock_guard lock(_impl->mutex);
    (void)::send(_impl->events_fd, &event, sizeof(event), MSG_NOSIGNAL);
}

} // namespace test

#else

namespace test
{

struct FakeGpioChip::Impl
{
};

FakeGpioChip::FakeGpioChip(std::unique_ptr<Impl> impl): _impl(std::move(impl)) {}

FakeGpioChip::~FakeGpioChip() = default;

std::unique_ptr<FakeGpioChip> FakeGpioChip::create()
{
    return nullptr;
}

FakeGpioChip::Request FakeGpioChip::last_request() const
{
    return {};
}

void FakeGpioChip::set_error(int) {}

void FakeGpioChip::unplug() {}

void FakeGpioChip::set_value(bool) {}

bool FakeGpioChip::value() const
{
    return false;
}

void FakeGpioChip::send_edge(bool, uint64_t, uint32_t) {}

} // namespace test

#endif
