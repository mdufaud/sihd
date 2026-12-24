#include <stdexcept>

#include <sihd/gps/DevLocator.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/time.hpp>

#include "FixPorts.hpp"

using namespace sihd::util;

namespace sihd::gps
{

SIHD_REGISTER_FACTORY(DevLocator)

SIHD_LOGGER;

namespace
{

// above the 5 s the windows Locator waits before it declares a silent service ready
const Duration ready_timeout(time::seconds(6));

} // namespace

DevLocator::DevLocator(const std::string & name, Node *parent):
    sihd::core::Device(name, parent),
    _ports(std::make_unique<FixPorts>())
{
    this->set_report_interval(1000);
    this->set_high_accuracy(false);
    _on_position.set_method([this](Locator *locator) {
        if (const std::optional<Fix> fix = locator->last_fix(); fix.has_value())
            _ports->write(*fix);
    });
    _worker.set_runnable(this);
    this->add_conf("report_interval", &DevLocator::set_report_interval);
    this->add_conf("high_accuracy", &DevLocator::set_high_accuracy);
}

DevLocator::~DevLocator()
{
    // not is_running(): the worker of a refused location has ended, the device is still started
    if (this->device_state() == ServiceController::Running)
        this->stop();
}

bool DevLocator::is_running() const
{
    return _worker.is_worker_running();
}

bool DevLocator::set_report_interval(int milliseconds)
{
    if (this->is_running())
        throw std::logic_error("DevLocator: cannot change the report interval while running");
    if (milliseconds < 0)
    {
        SIHD_LOG(error, "DevLocator: the report interval must not be negative, got {}", milliseconds);
        return false;
    }
    _report_interval = milliseconds;
    return true;
}

bool DevLocator::set_high_accuracy(bool active)
{
    if (this->is_running())
        throw std::logic_error("DevLocator: cannot change the accuracy while running");
    _high_accuracy = active;
    return true;
}

bool DevLocator::on_init()
{
    return _ports->declare(*this);
}

bool DevLocator::on_start()
{
    if constexpr (!Locator::supported)
    {
        SIHD_LOG(error, "DevLocator: the location service is not supported on this platform");
        return false;
    }
    // a new one for each start: a run the system ended stays ready
    _locator = std::make_unique<Locator>("locator");
    if (!_locator->set_report_interval(Duration(time::milli(_report_interval)))
        || !_locator->set_high_accuracy(_high_accuracy))
        return false;
    _locator->add_observer(&_on_position);
    if (!_worker.start_worker("DevLocator"))
        return false;

    if (!_locator->wait_ready(ready_timeout))
    {
        SIHD_LOG(error, "DevLocator: the location service did not become ready in time");
        // a refused run has ended: there is nothing to stop
        if (_locator->is_running())
            _locator->stop();
        _worker.stop_worker();
        return false;
    }
    return true;
}

bool DevLocator::on_stop()
{
    // a run the system ended has nothing left to stop
    if (_locator->is_running())
        _locator->stop();
    _worker.stop_worker();
    return true;
}

bool DevLocator::on_reset()
{
    _locator.reset();
    return true;
}

bool DevLocator::run()
{
    const bool located = _locator->start();
    // the system ended a run that was ready: the last position does not hold anymore
    if (!located && _locator->is_ready())
        _ports->write(Fix {});
    return located;
}

} // namespace sihd::gps
