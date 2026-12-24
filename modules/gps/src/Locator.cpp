#include <stdexcept>

#include <sihd/gps/Locator.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/time.hpp>

using namespace sihd::util;

namespace sihd::gps
{

SIHD_REGISTER_FACTORY(Locator)

Locator::Locator(const std::string & name, Node *parent): Named(name, parent)
{
    this->set_report_interval(Duration(time::seconds(1)));
    this->set_high_accuracy(false);
    // the conf is in milliseconds
    this->add_conf<time::UnixTime>("report_interval", [this](time::UnixTime milliseconds) {
        return this->set_report_interval(Duration(time::milli(milliseconds)));
    });
    this->add_conf("high_accuracy", &Locator::set_high_accuracy);
}

Locator::~Locator()
{
    if (this->is_running())
        this->stop();
}

bool Locator::set_report_interval(Duration interval)
{
    if (this->is_running())
        throw std::logic_error("Locator: cannot change the report interval while running");
    if (interval < Duration(0))
        return false;
    _report_interval = interval;
    return true;
}

bool Locator::set_high_accuracy(bool active)
{
    if (this->is_running())
        throw std::logic_error("Locator: cannot change the accuracy while running");
    _high_accuracy = active;
    return true;
}

std::optional<Fix> Locator::last_fix() const
{
    auto lock = _waitable.guard();
    return _last_fix;
}

bool Locator::on_start()
{
    {
        auto lock = _waitable.guard();
        _last_fix.reset();
    }
    return this->_locate();
}

bool Locator::on_stop()
{
    {
        // the service flag is already set: passing by the mutex cannot slip between a check and a wait
        auto lock = _waitable.guard();
    }
    _waitable.notify_all();
    return true;
}

void Locator::_publish(const Fix & fix)
{
    {
        auto lock = _waitable.guard();
        _last_fix = fix;
    }
    this->notify_observers(this);
}

} // namespace sihd::gps
