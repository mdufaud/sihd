#ifndef __SIHD_UTIL_COLLECTOR_HPP__
#define __SIHD_UTIL_COLLECTOR_HPP__

#include <atomic>

#include <sihd/util/ABlockingService.hpp>
#include <sihd/util/IProvider.hpp>
#include <sihd/util/Observable.hpp>
#include <sihd/util/Waitable.hpp>

namespace sihd::util
{

template <typename T>
class Collector: public Observable<Collector<T>>,
                 public ABlockingService
{
    public:
        Collector(IProvider<T> *provider = nullptr, Duration duration = std::chrono::milliseconds(1)):
            _provider_ptr(provider),
            _running(false),
            _wait_duration(duration)
        {
        }

        ~Collector()
        {
            if (this->is_running())
            {
                this->stop();
                this->service_wait_stop();
            }
        }

        bool collect()
        {
            if (this->can_collect() && _provider_ptr->provide(&_data))
            {
                this->notify_observers(this);
                return true;
            }
            return false;
        }

        void set_timeout(Duration duration) { _wait_duration = duration; }
        void set_provider(IProvider<T> *ptr) { _provider_ptr = ptr; }

        T data() const { return _data; }
        IProvider<T> *provider() const { return _provider_ptr; }
        Duration timeout_duration() const { return _wait_duration; }
        bool can_collect() const { return _provider_ptr != nullptr && _provider_ptr->providing(); }

    protected:
        bool on_start() override
        {
            if (_provider_ptr == nullptr)
                return false;
            // a stop() is read from the controller flag: this reset never erases it
            _running = true;
            this->service_set_ready();
            while (_running && !this->service_stop_requested() && _provider_ptr->providing())
            {
                if (_provider_ptr->provide(&_data))
                    this->notify_observers(this);
                else
                    _waitable.wait_for(_wait_duration,
                                       [this] { return _running == false || this->service_stop_requested(); });
            }
            return true;
        }

        bool on_stop() override
        {
            {
                auto lock = _waitable.guard();
                _running = false;
                _waitable.notify();
            }
            return true;
        }

    private:
        T _data;
        IProvider<T> *_provider_ptr;

        std::atomic<bool> _running;
        Duration _wait_duration;

        std::mutex _run_mutex;
        Waitable _waitable;
};

} // namespace sihd::util

#endif
