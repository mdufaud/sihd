#ifndef __SIHD_SYS_SIGWATCHER_HPP__
#define __SIHD_SYS_SIGWATCHER_HPP__

#include <functional>
#include <list>
#include <mutex>
#include <span>
#include <thread>

#include <sihd/sys/EventPoll.hpp>
#include <sihd/sys/SigHandler.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Configurable.hpp>
#include <sihd/util/Named.hpp>
#include <sihd/util/Node.hpp>
#include <sihd/util/Observable.hpp>
#include <sihd/util/Timestamp.hpp>
#include <sihd/util/Worker.hpp>

// signalfd is only available on Linux (not Android, not Emscripten)
#if defined(__SIHD_LINUX__) && !defined(__SIHD_ANDROID__) && !defined(__SIHD_EMSCRIPTEN__)
# define SIHD_HAS_SIGNALFD 1
#endif

// other POSIX targets (macOS/BSD/Android) use a dedicated sigwait thread instead of polling
#if !defined(__SIHD_WINDOWS__) && !defined(__SIHD_EMSCRIPTEN__) && !defined(SIHD_HAS_SIGNALFD)
# define SIHD_HAS_SIGWAIT 1
#endif

#if defined(SIHD_HAS_SIGNALFD) || defined(SIHD_HAS_SIGWAIT)
# define SIHD_HAS_SIGSET 1
#endif

namespace sihd::sys
{

class SigWatcher: public sihd::util::Named,
                  public sihd::util::Configurable,
                  public sihd::util::Observable<SigWatcher>
{
    public:
        using Callback = std::function<void(int)>;

        SigWatcher(const std::string & name, sihd::util::Node *parent = nullptr);

        /**
         * @brief Simple constructor with signals and callback, auto-starts the watcher
         * @param signals List of signals to watch (e.g., {SIGINT, SIGTERM})
         * @param callback Function called when a signal is received
         */
        SigWatcher(std::initializer_list<int> signals, Callback callback);

        ~SigWatcher();

        bool set_polling_frequency(double frequency);

        bool add_signal(int sig);
        bool rm_signal(int sig);

        bool add_signals(std::span<const int> signals);
        bool rm_signals(std::span<const int> signals);

        bool call_previous_handler(int sig);

        bool start();
        // from its own callback only requests the stop: the next stop() or the destructor completes it
        bool stop();
        bool is_running() const;

        const std::vector<int> & catched_signals() const { return _signals_to_handle; };

    private:
        struct SigControl
        {
                SigHandler sig_handler;
                size_t last_received;
        };

        void _run_polling_loop();
        void _collect_handled_signals();
        void _notify_signals();

#if defined(SIHD_HAS_SIGSET)
        sigset_t _sigset;
#endif
#if defined(SIHD_HAS_SIGNALFD)
        void _run_signalfd_loop();
        int _signalfd;
        EventPoll _poll;
#endif
#if defined(SIHD_HAS_SIGWAIT)
        void _run_sigwait_loop();
#endif

        std::mutex _mutex;
        // a SigHandler restores the previous disposition when destroyed: its node never moves
        std::list<SigControl> _sig_controllers;

        std::vector<int> _signals;
        std::vector<int> _signals_to_handle;

        Callback _callback;

        sihd::util::Worker _worker;
        std::atomic<bool> _running;
        std::atomic<std::thread::id> _notifying_thread;
        std::atomic<sihd::util::Duration> _polling_interval_ns;
};

} // namespace sihd::sys

#undef SIHD_HAS_SIGNALFD
#undef SIHD_HAS_SIGWAIT
#undef SIHD_HAS_SIGSET

#endif
