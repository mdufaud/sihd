#ifndef __SIHD_GPS_DEVLOCATOR_HPP__
#define __SIHD_GPS_DEVLOCATOR_HPP__

#include <memory>
#include <string>

#include <sihd/core/Device.hpp>
#include <sihd/gps/Locator.hpp>
#include <sihd/util/Handler.hpp>
#include <sihd/util/IRunnable.hpp>
#include <sihd/util/Worker.hpp>

namespace sihd::gps
{

class FixPorts;

// positions of the system location service, same output ports as DevNmea
class DevLocator: public sihd::core::Device,
                  protected sihd::util::IRunnable
{
    public:
        DevLocator(const std::string & name, sihd::util::Node *parent = nullptr);
        virtual ~DevLocator();

        bool is_running() const override;

        // both throw std::logic_error while running
        bool set_report_interval(int milliseconds);
        bool set_high_accuracy(bool active);

    protected:
        bool on_init() override;
        bool on_start() override;
        bool on_stop() override;
        bool on_reset() override;

        bool run() override;

    private:
        std::unique_ptr<FixPorts> _ports;
        sihd::util::Handler<Locator *> _on_position;
        std::unique_ptr<Locator> _locator;
        sihd::util::Worker _worker;
        int _report_interval;
        bool _high_accuracy;
};

} // namespace sihd::gps

#endif
