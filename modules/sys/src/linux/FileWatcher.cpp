#include <list>
#include <stdexcept>

#include <sihd/sys/FileWatcher.hpp>
#include <sihd/sys/Poll.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Handler.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Result.hpp>

// inotify backend. emscripten ships none -> FileWatcher is a no-op stub there.
#if !defined(__SIHD_EMSCRIPTEN__)
# define FILEWATCHER_BACKEND
# define INOTIFY_ENABLED

# define EVENT_SIZE (sizeof(struct inotify_event))
# define EVENT_BUFFER_LEN (5 * (EVENT_SIZE + NAME_MAX))

# include <sys/inotify.h>
# include <sys/ioctl.h>
# include <unistd.h>

#endif

namespace sihd::sys
{

using enum sihd::util::ErrorCode;
using namespace sihd::util;

SIHD_LOGGER;

struct FileWatcher::Impl: public IHandler<sihd::sys::Poll *>
{
        // paths of one inode share a watch descriptor
        struct Watcher
        {
                std::string path;
                int watch_fd = -1;
        };

        // a move waiting for its second half
        struct Move
        {
                uint32_t cookie;
                size_t event_index;
        };

        Impl(std::vector<FileWatcherEvent> & events): _events(events)
        {
#if defined(FILEWATCHER_BACKEND)
            _buffer.resize(EVENT_BUFFER_LEN);
#endif
        }
        ~Impl() { this->terminate(); }

        std::string _buffer;
        std::vector<FileWatcherEvent> & _events;

        int _inotify_fd = -1;
        Poll _poll;
        std::list<Watcher> _watchers;

        void handle(Poll *poll);
        void add_events(const struct inotify_event & event, std::vector<Move> & moves);

        void init();
        Result<void> add_watch(const std::string & path);
        bool rm_watch(const std::string & path);
        bool is_watching(const std::string & path);
        void terminate();
        bool poll_new_events(int milliseconds_timeout);
};

bool FileWatcher::Impl::is_watching(const std::string & path)
{
    return std::find_if(_watchers.begin(), _watchers.end(), [path](const Watcher & w) { return w.path == path; })
           != _watchers.end();
}

bool FileWatcher::Impl::rm_watch(const std::string & path)
{
    auto it = std::find_if(_watchers.begin(), _watchers.end(), [path](const Watcher & w) { return w.path == path; });
    const bool found = it != _watchers.end();
    if (found)
    {
        const int watch_fd = it->watch_fd;
        _watchers.erase(it);
#if defined(INOTIFY_ENABLED)
        if (std::ranges::none_of(_watchers, [watch_fd](const Watcher & w) { return w.watch_fd == watch_fd; }))
            inotify_rm_watch(_inotify_fd, watch_fd);
#endif
    }
    return found;
}

void FileWatcher::Impl::init()
{
#if defined(INOTIFY_ENABLED)
    _inotify_fd = inotify_init();
    if (_inotify_fd < 0)
    {
        throw std::runtime_error(os::last_error_str());
    }
    _poll.set_limit(1);
    _poll.set_read_fd(_inotify_fd);
    _poll.add_observer(this);
#else
    (void)this;
#endif
}

Result<void> FileWatcher::Impl::add_watch(const std::string & path)
{
#if defined(INOTIFY_ENABLED)
    if (this->is_watching(path))
        return {};

    int watch_fd = inotify_add_watch(_inotify_fd, path.c_str(), IN_ALL_EVENTS);
    if (watch_fd < 0)
        return std::unexpected(Error::from_errno("could not watch '{}'", path));
    _watchers.emplace_back(Watcher {.path = path, .watch_fd = watch_fd});

    return {};
#else
    (void)path;
    return std::unexpected(Error(not_supported, "no watch backend on this platform"));
#endif
}

bool FileWatcher::Impl::poll_new_events(int milliseconds_timeout)
{
#if defined(INOTIFY_ENABLED)
    return _inotify_fd >= 0 && _poll.poll(milliseconds_timeout) > 0;
#else
    (void)milliseconds_timeout;
    return false;
#endif
}

void FileWatcher::Impl::terminate()
{
#if defined(INOTIFY_ENABLED)
    _watchers.clear();
    if (_inotify_fd >= 0)
    {
        _poll.clear_fd(_inotify_fd);
        close(_inotify_fd);
        _inotify_fd = -1;
    }
#endif
}

#if defined(INOTIFY_ENABLED)

void FileWatcher::Impl::add_events(const struct inotify_event & event, std::vector<Move> & moves)
{
    if (event.mask & IN_Q_OVERFLOW)
    {
        _events.emplace_back(FileWatcherEvent {.type = FileWatcherEventType::overflow, .watch_path = ""});
        return;
    }

    FileWatcherEventType type;
    if (event.mask & IN_CREATE)
        type = FileWatcherEventType::created;
    else if (event.mask & IN_DELETE)
        type = FileWatcherEventType::deleted;
    else if (event.mask & IN_MODIFY)
        type = FileWatcherEventType::modified;
    else if (event.mask & IN_OPEN)
        type = FileWatcherEventType::opened;
    else if (event.mask & IN_ACCESS)
        type = FileWatcherEventType::accessed;
    else if (event.mask & IN_CLOSE)
        type = FileWatcherEventType::closed;
    // deleted and created until the other half of the move is read
    else if (event.mask & IN_MOVED_FROM)
        type = FileWatcherEventType::deleted;
    else if (event.mask & IN_MOVED_TO)
        type = FileWatcherEventType::created;
    else if (event.mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT | IN_IGNORED))
        type = FileWatcherEventType::terminated;
    else
        return;

    std::vector<std::string> paths;
    for (const Watcher & watcher : _watchers)
    {
        if (watcher.watch_fd == event.wd)
            paths.emplace_back(watcher.path);
    }
    // the last events of an unwatched path still come in
    if (paths.empty())
        return;

    for (const std::string & path : paths)
    {
        FileWatcherEvent fw_event;
        fw_event.type = type;
        fw_event.watch_path = path;
        if (event.len > 0)
            fw_event.filename = std::string(event.name);

        if (event.mask & IN_MOVED_TO)
        {
            const auto from = std::ranges::find_if(moves, [this, &event, &path](const Move & move) {
                return move.cookie == event.cookie && _events[move.event_index].watch_path == path;
            });
            if (from != moves.end())
            {
                FileWatcherEvent & renamed = _events[from->event_index];
                renamed.type = FileWatcherEventType::renamed;
                renamed.old_filename = std::move(renamed.filename);
                renamed.filename = std::move(fw_event.filename);
                moves.erase(from);
                continue;
            }
        }
        if (event.mask & IN_MOVED_FROM)
            moves.emplace_back(Move {.cookie = event.cookie, .event_index = _events.size()});

        _events.emplace_back(std::move(fw_event));
        if (type == FileWatcherEventType::terminated)
            this->rm_watch(path);
    }
}

#endif

void FileWatcher::Impl::handle(Poll *poll)
{
#if defined(INOTIFY_ENABLED)
    for (const auto & event : poll->events())
    {
        if (event.readable)
        {
            int avail;
            if (ioctl(_inotify_fd, FIONREAD, &avail) < 0)
            {
                SIHD_LOG(error, "FileWatcher: ioctl error {}", os::last_error_str());
                return;
            }
            if (avail > (int)_buffer.size())
            {
                _buffer.resize(avail);
            }

            ssize_t length = read(_inotify_fd, _buffer.data(), avail);
            if (length < 0)
            {
                SIHD_LOG(error, "FileWatcher: read error {}", os::last_error_str());
                return;
            }
            else if ((int)length != avail)
            {
                SIHD_LOG(error, "FileWatcher: read event size error {} != {}", length, avail);
                return;
            }

            std::vector<Move> moves;
            int offset = 0;
            while (offset < length)
            {
                struct inotify_event *event = (struct inotify_event *)&_buffer.data()[offset];
                this->add_events(*event, moves);
                offset += EVENT_SIZE + event->len;
            }
        }
        if (event.closed || event.error)
        {
            for (auto & watcher : _watchers)
            {
                _events.emplace_back(
                    FileWatcherEvent {.type = FileWatcherEventType::terminated, .watch_path = watcher.path});
            }
            this->terminate();
        }
    }
#else
    (void)poll;
#endif
}

FileWatcher::FileWatcher()
{
    _impl = std::make_unique<FileWatcher::Impl>(_events);
    _impl->init();
};

FileWatcher::FileWatcher(const std::string & path): FileWatcher()
{
    auto watched = _impl->add_watch(path);
    if (!watched)
        throw std::runtime_error(watched.error().message);
}

FileWatcher::FileWatcher(const std::string & path, Duration run_timeout): FileWatcher(path)
{
    this->set_run_timeout(run_timeout);
}

FileWatcher::~FileWatcher() = default;

bool FileWatcher::run()
{
    _events.clear();
    const bool success = _impl->poll_new_events(_run_timeout.milliseconds_int());
    if (success)
        this->notify_observers(this);
    return success;
}

Result<void> FileWatcher::watch(const std::string & path)
{
    return _impl->add_watch(path);
}

bool FileWatcher::unwatch(const std::string & path)
{
    return _impl->rm_watch(path);
}

bool FileWatcher::is_watching(const std::string & path) const
{
    return _impl->is_watching(path);
}

void FileWatcher::clear()
{
    while (!_impl->_watchers.empty())
        _impl->rm_watch(std::string(_impl->_watchers.front().path));
}

} // namespace sihd::sys
