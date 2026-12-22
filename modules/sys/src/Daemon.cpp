#include <csignal>

#include <sihd/sys/Daemon.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/sys/signal.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/str.hpp>

#if !defined(__SIHD_WINDOWS__)
# include <fcntl.h>
# include <unistd.h>
#endif

namespace sihd::sys
{

using namespace sihd::util;

SIHD_REGISTER_FACTORY(Daemon)

SIHD_LOGGER;

Daemon::Daemon(const std::string & name, Node *parent): Named(name, parent)
{
    _signals_handled = false;
    _umask = 0077;
#if !defined(__SIHD_WINDOWS__)
    _working_dir_path = "/";
    _pid_file_path = fmt::format("/var/lock/{}_daemon.lock", this->name());
#else
    _working_dir_path = fs::home_path();
#endif
    this->add_conf("user", static_cast<bool (Daemon::*)(const std::string &)>(&Daemon::set_user));
    this->add_conf("group", static_cast<bool (Daemon::*)(const std::string &)>(&Daemon::set_group));
    this->add_conf("pid_file", &Daemon::set_pid_file_path);
    this->add_conf("working_dir", &Daemon::set_working_dir_path);
    this->add_conf("umask", static_cast<bool (Daemon::*)(const std::string &)>(&Daemon::set_umask));
}

Daemon::~Daemon()
{
    this->_remove_pid_file();
}

bool Daemon::_set_drop_target(const user::UserId & user_id)
{
    if (!user_id.valid())
    {
        SIHD_LOG(error, "Daemon: cannot drop to an invalid user");
        return false;
    }
    if (_group_explicit)
    {
        _user = user_id;
        return true;
    }
    const auto group_id = user::primary_group_of(user_id);
    if (!group_id.has_value())
    {
        SIHD_LOG(error, "Daemon: no primary group for user {}", user_id.to_string());
        return false;
    }
    _user = user_id;
    _group = *group_id;
    return true;
}

bool Daemon::_set_group(const user::GroupId & group_id)
{
    if (!group_id.valid())
    {
        SIHD_LOG(error, "Daemon: cannot drop to an invalid group");
        return false;
    }
    _group = group_id;
    _group_explicit = true;
    return true;
}

bool Daemon::set_umask(mode_t mask)
{
    constexpr mode_t max_mask = 0777;
    if constexpr (!Daemon::supported)
    {
        SIHD_LOG(error, "Daemon: umask is not supported on this platform");
        return false;
    }
    if (mask > max_mask)
    {
        SIHD_LOG(error, "Daemon: umask {:#o} is over {:#o}", mask, max_mask);
        return false;
    }
    _umask = mask;
    return true;
}

bool Daemon::set_umask(const std::string & octal_mask)
{
    constexpr uint16_t octal_base = 8;
    const auto mask = str::convert_from_string<mode_t>(octal_mask, octal_base);
    // the conversion stops at the first digit outside the base: "0999" would read as 0
    if (!mask || octal_mask.find_first_not_of("01234567") != std::string::npos)
    {
        SIHD_LOG(error, "Daemon: umask '{}' is not octal", octal_mask);
        return false;
    }
    return this->set_umask(*mask);
}

bool Daemon::set_pid_file_path(std::string_view path)
{
    _pid_file_path = path;
    return true;
}

bool Daemon::set_working_dir_path(std::string_view path)
{
    _working_dir_path = path;
    return true;
}

bool Daemon::_handle_signals()
{
    if (_signals_handled)
        return true;
    bool ret = true;
    int sig = 1;
    while (sig < 65)
    {
#ifdef SIGKILL
        if (sig == SIGKILL || sig == SIGSTOP)
        {
            ++sig;
            continue;
        }
#endif
        auto handled = signal::handle(sig);
        if (SIHD_UNEXPECTED_LOG(handled))
            ret = false;
        ++sig;
    }
    signal::set_exit_config({.on_stop = false,
                             .on_termination = false,
                             .on_dump = true,
                             .log_signal = true,
                             // a crash must not look like a clean exit to a supervisor
                             .exit_with_sig_number = true});
    _signals_handled = true;
    return ret;
}

void Daemon::_remove_pid_file()
{
    // without the lock the pid file belongs to the daemon that holds it
    if (!_lock.owns_lock())
        return;
    // windows cannot remove an open file, posix removes it while the lock still guards it
    if constexpr (!build::is_windows)
        SIHD_UNEXPECTED_LOG(fs::remove_file(_pid_file_path));
    _lock.unlock();
    (void)_pid_file_mutex.file().close();
    if constexpr (build::is_windows)
        SIHD_UNEXPECTED_LOG(fs::remove_file(_pid_file_path));
}

bool Daemon::_lock_pid_file()
{
    if (_lock.owns_lock())
        return true;

#if !defined(__SIHD_WINDOWS__)
    // fopen follows links: root would truncate and give away the target
    const int fd = ::open(_pid_file_path.c_str(), O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0666);
    if (fd < 0)
    {
        SIHD_LOG(error, "Daemon: cannot open pid file '{}': {}", _pid_file_path, os::last_error_str());
        return false;
    }
    FileMutex tmp(File(fd, "a+"));
    if (!tmp.file().is_open())
    {
        ::close(fd);
        return false;
    }
#else
    FileMutex tmp(_pid_file_path, true);
#endif
    _pid_file_mutex = std::move(tmp);

    _lock = std::unique_lock(_pid_file_mutex, std::defer_lock);
    if (_lock.try_lock() == false)
    {
        SIHD_LOG(error, "Daemon: cannot lock file");
        return false;
    }
    return true;
}

bool Daemon::_write_pid_file()
{
    File & file = _pid_file_mutex.file();

    if (file.is_open() == false)
        return false;
    // opened in append mode so a file locked by another daemon is never emptied: drop a stale pid once the lock is ours
#if !defined(__SIHD_WINDOWS__)
    if (::ftruncate(file.fd(), 0) != 0)
    {
        SIHD_LOG(error, "Daemon: cannot empty pid file: {}", os::last_error_str());
        return false;
    }
#else
    if (SIHD_UNEXPECTED_LOG(fs::truncate(_pid_file_path, 0)))
        return false;
#endif

    std::string towrite = str::to_dec(os::pid()) + "\n";
    auto wrote = file.write(towrite);
    if (SIHD_UNEXPECTED_LOG(wrote))
        return false;
    if (*wrote != towrite.size())
    {
        SIHD_LOG(error, "Daemon: pid file short write: {}/{}", *wrote, towrite.size());
        return false;
    }
    // a pid file exists to be read by a supervisor while the daemon lives: stdio buffering must not hold it
    if (SIHD_UNEXPECTED_LOG(file.flush()))
        return false;

    return true;
}

} // namespace sihd::sys
