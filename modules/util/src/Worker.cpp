#include <stdexcept>
#include <system_error>

#include <sihd/util/Logger.hpp>
#include <sihd/util/ScopedModifier.hpp>
#include <sihd/util/Worker.hpp>
#include <sihd/util/thread.hpp>
#include <sihd/util/time.hpp>

namespace sihd::util
{

SIHD_LOGGER;

Worker::Worker(): _started(false), _running(false), _sync_start(false), _start_sync(2) {}

Worker::Worker(IRunnable *runnable): Worker()
{
    this->set_runnable(runnable);
}

Worker::Worker(std::function<bool()> method): Worker()
{
    this->set_method(method);
}

Worker::~Worker()
{
    this->stop_worker();
}

void Worker::set_method(std::function<bool()> method)
{
    // a worker being stopped is no longer started while its method still runs
    if (this->is_worker_started() || this->is_worker_running())
        throw std::logic_error("Cannot set a method while the worker is started");
    _run_method = std::move(method);
}

void Worker::set_runnable(IRunnable *runnable)
{
    this->set_method([runnable] { return runnable->run(); });
}

bool Worker::start_worker(std::string_view name)
{
    if (_started.exchange(true) == true)
        return true;

    if (!_run_method)
    {
        _started = false;
        SIHD_LOG(error, "Worker: cannot start worker '{}': nothing to run", name);
        return false;
    }

    bool ret = this->on_worker_start();

    if (ret)
    {
        _worker_thread_name = name;
        try
        {
            _worker_thread = std::thread(&Worker::pre_run, this);
        }
        catch (const std::system_error & err)
        {
            SIHD_LOG(error, "Worker: could not start worker '{}': {}", name, err.what());
            _started = false;
            return false;
        }
    }

    _started = ret;
    return ret;
}

bool Worker::start_sync_worker(std::string_view name)
{
    if (_started)
        return true;
    ScopedModifier modifier(_sync_start, false);
    _sync_start = true;
    bool ret = this->start_worker(name);
    if (ret)
        _start_sync.sync();
    return ret;
}

bool Worker::pre_run()
{
    ScopedModifier modifier(_running, true);
    SIHD_UNEXPECTED_LOG(thread::set_name(_worker_thread_name));
    if (_sync_start)
        _start_sync.sync();
    return this->run();
}

bool Worker::run()
{
    return _run_method();
}

bool Worker::stop_worker()
{
    if (_started && _worker_thread.get_id() == std::this_thread::get_id())
        throw std::logic_error("Worker: cannot be stopped from its own thread: " + _worker_thread_name);
    if (_started.exchange(false) == false)
        return true;
    bool ret = this->on_worker_stop();
    if (_worker_thread.joinable())
        _worker_thread.join();
    return ret;
}

bool Worker::on_worker_start()
{
    return true;
}

bool Worker::on_worker_stop()
{
    return true;
}

} // namespace sihd::util
