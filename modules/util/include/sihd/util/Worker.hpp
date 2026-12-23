#ifndef __SIHD_UTIL_WORKER_HPP__
#define __SIHD_UTIL_WORKER_HPP__

#include <atomic>
#include <mutex>
#include <thread>

#include <sihd/util/Configurable.hpp>
#include <sihd/util/IRunnable.hpp>
#include <sihd/util/Synchronizer.hpp>
#include <sihd/util/fwd.hpp>

namespace sihd::util
{

/**
 * @brief A simple thread controller starting a Runnable in a named thread
 *
 */
class Worker: protected IRunnable
{
    public:
        Worker();
        Worker(IRunnable *runnable);
        Worker(std::function<bool()> method);
        ~Worker();

        // both throw std::logic_error while the worker is started: the method may be executing
        void set_method(std::function<bool()> method);
        void set_runnable(IRunnable *runnable);
        virtual bool start_worker(std::string_view name);
        virtual bool start_sync_worker(std::string_view name);
        virtual bool stop_worker();
        virtual bool is_worker_running() const { return _running; }
        virtual bool is_worker_started() const { return _started; }

    protected:
        virtual bool run();
        virtual bool on_worker_start();
        virtual bool on_worker_stop();

        virtual bool pre_run();

    private:
        std::string _worker_thread_name;
        std::function<bool()> _run_method;

        std::atomic<bool> _started;
        std::atomic<bool> _running;
        bool _sync_start;
        Synchronizer _start_sync;
        std::thread _worker_thread;
};

} // namespace sihd::util

#endif