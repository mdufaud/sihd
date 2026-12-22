#ifndef __SIHD_SYS_TEST_FAKEGPIOCHIP_HPP__
#define __SIHD_SYS_TEST_FAKEGPIOCHIP_HPP__

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace test
{

class FakeGpioChip
{
    public:
        static constexpr std::string_view path = "/dev/gpiochip0";

        struct Request
        {
                uint32_t offset = 0;
                // GPIO_V2_LINE_FLAG_*
                uint64_t flags = 0;
                std::string consumer;
                std::optional<uint32_t> debounce_us = std::nullopt;
                std::optional<bool> output_value = std::nullopt;
        };

        // nullptr outside umockdev-wrapper or without umockdev
        static std::unique_ptr<FakeGpioChip> create();

        ~FakeGpioChip();

        Request last_request() const;
        // the next ioctls fail with this errno, 0 to answer them again
        void set_error(int error);
        void unplug();
        void set_value(bool active);
        bool value() const;
        // a line opened with edges only: the kernel would report this one
        void send_edge(bool rising, uint64_t timestamp_ns, uint32_t sequence);

    private:
        struct Impl;

        explicit FakeGpioChip(std::unique_ptr<Impl> impl);

        std::unique_ptr<Impl> _impl;
};

} // namespace test

#endif
