#ifndef __SIHD_SYS_LINUX_GPIOLINE_HPP__
#define __SIHD_SYS_LINUX_GPIOLINE_HPP__

#include <cstdint>
#include <string>

#include <sihd/util/Duration.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/Timestamp.hpp>
#include <sihd/util/build.hpp>

#if !defined(__SIHD_LINUX__)
# error "sihd/sys/linux headers are linux only"
#endif

namespace sihd::sys::linux_
{

// one line of a gpio chip (/dev/gpiochipN), held until close: its values are active or inactive, not volts
class GpioLine
{
    public:
        static constexpr bool supported = sihd::util::build::is_linux && !sihd::util::build::is_emscripten;

        // the resistor that sets an input nothing drives
        enum class Bias
        {
            as_is,
            disabled,
            pull_up,
            pull_down,
        };

        enum class Edge
        {
            none,
            rising,
            falling,
            both,
        };

        // open_drain only drives low, open_source only high: the other level comes from a resistor
        enum class Drive
        {
            push_pull,
            open_drain,
            open_source,
        };

        struct InputOptions
        {
                // 0 volt reads active
                bool active_low = false;
                Bias bias = Bias::as_is;
                Edge edge = Edge::none;
                // shorter changes are ignored
                sihd::util::Duration debounce = sihd::util::Duration(0);
                // who holds the line, shown by gpioinfo: 31 characters at most
                std::string consumer = {};
        };

        struct OutputOptions
        {
                // active drives 0 volt
                bool active_low = false;
                Drive drive = Drive::push_pull;
                // the value the line takes when it opens
                bool active = false;
                std::string consumer = {};
        };

        struct Event
        {
                // rising: the line became active
                bool rising = false;
                sihd::util::Timestamp timestamp;
                // counts the edges since the open from 1: a gap means lost events
                uint32_t sequence = 0;
        };

        GpioLine();
        GpioLine(GpioLine && other);
        GpioLine & operator=(GpioLine && other);
        ~GpioLine();

        GpioLine(const GpioLine &) = delete;
        GpioLine & operator=(const GpioLine &) = delete;

        // would_block while another program holds the line
        sihd::util::Result<void>
            open_input(const std::string & chip_path, uint32_t offset, const InputOptions & options);
        sihd::util::Result<void>
            open_output(const std::string & chip_path, uint32_t offset, const OutputOptions & options);
        void close();

        // closed once the chip was unplugged, as write and wait_edge
        sihd::util::Result<bool> read();
        // invalid_argument on an input
        sihd::util::Result<void> write(bool active);
        // a negative timeout waits forever, zero does not wait, invalid_argument when opened without edge
        sihd::util::Result<Event> wait_edge(sihd::util::Duration timeout);

        bool is_open() const;
        // readable when wait_edge has an edge to return
        int fd() const;

    private:
        sihd::util::Result<void> _check_open() const;
        void _hold(int fd, bool has_edges, const std::string & chip_path, uint32_t offset);

        int _fd;
        bool _has_edges;
        std::string _name;
};

} // namespace sihd::sys::linux_

#endif
