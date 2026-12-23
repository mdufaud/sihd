#include <exception>
#include <stdexcept>

#include <sihd/util/AWorkerService.hpp>
#include <sihd/util/thread.hpp>

namespace sihd::util
{

AWorkerService::AWorkerService(std::string_view thread_name): AThreadedService(thread_name), stop_requested(false)
{
    this->set_service_nb_thread(1);
    _worker.set_runnable(this);
}

AWorkerService::~AWorkerService() = default;

bool AWorkerService::run()
{
    this->notify_service_thread_started();
    return this->on_work_start();
}

bool AWorkerService::on_start()
{
    this->stop_requested = false;
    return _worker.start_worker(this->thread_name());
}

bool AWorkerService::on_stop()
{
    this->stop_requested = true;
    this->on_work_stop();
    try
    {
        return _worker.stop_worker();
    }
    catch (const std::logic_error &)
    {
        // a stop from its own thread: a Scheduler would only log the exception of its task
        std::terminate();
    }
}

bool AWorkerService::is_running() const
{
    return _worker.is_worker_running();
}

} // namespace sihd::util
