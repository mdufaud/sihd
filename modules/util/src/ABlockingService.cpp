#include <sihd/util/ABlockingService.hpp>
#include <sihd/util/ScopedModifier.hpp>

namespace sihd::util
{

ABlockingService::ABlockingService(): _running(false), _ready(false), _wait_stop(true) {}

void ABlockingService::set_service_wait_stop(bool active)
{
    _wait_stop = active;
}

void ABlockingService::service_set_ready()
{
    {
        auto lock = _waitable.guard();
        this->_ready = true;
    }
    _waitable.notify_all();
}

bool ABlockingService::service_stop_requested() const
{
    return _service_controller.stop_requested();
}

bool ABlockingService::is_ready() const
{
    return _ready;
}

bool ABlockingService::is_running() const
{
    return _running;
}

bool ABlockingService::wait_ready(Duration timeout) const
{
    return _waitable.wait_for(timeout, [this]() { return this->is_ready(); });
}

bool ABlockingService::do_start()
{
    std::lock_guard lock(_running_mutex);
    {
        auto lock = _waitable.guard();
        this->_ready = false;
    }
    ScopedModifier running_thread(_running_thread, std::this_thread::get_id());
    ScopedModifier running(_running, true);
    return this->on_start();
}

bool ABlockingService::do_stop()
{
    bool ret = this->on_stop();
    {
        auto lock = _waitable.guard();
        this->_ready = false;
    }
    // stopped from its own on_start (an observer of the service): it ends when that call returns
    if (_wait_stop && _running_thread.load() != std::this_thread::get_id())
        this->service_wait_stop();
    return ret;
}

void ABlockingService::service_wait_stop() const
{
    std::lock_guard lock(_running_mutex);
}

} // namespace sihd::util
