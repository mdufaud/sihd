#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <sihd/sys/Daemon.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/sys/user.hpp>
#include <sihd/util/Logger.hpp>

namespace sihd::sys
{

using namespace sihd::util;

SIHD_LOGGER;

#if !defined(__SIHD_EMSCRIPTEN__)

namespace
{

// real, effective and saved: no other group can be taken back
bool runs_with_group(gid_t gid)
{
    gid_t real = 0;
    gid_t effective = 0;
    gid_t saved = 0;
    return getresgid(&real, &effective, &saved) == 0 && real == gid && effective == gid && saved == gid;
}

} // namespace

bool Daemon::set_user(const std::string & user_name)
{
    const auto user_id = user::user_id_of(user_name);
    if (!user_id.has_value())
    {
        SIHD_LOG(error, "Daemon: cannot resolve user '{}'", user_name);
        return false;
    }
    return this->_set_drop_target(*user_id);
}

bool Daemon::set_user(const user::UserId & user_id)
{
    return this->_set_drop_target(user_id);
}

bool Daemon::set_group(const std::string & group_name)
{
    const auto group_id = user::group_id_of(group_name);
    if (!group_id.has_value())
    {
        SIHD_LOG(error, "Daemon: cannot resolve group '{}'", group_name);
        return false;
    }
    return this->_set_group(*group_id);
}

bool Daemon::set_group(const user::GroupId & group_id)
{
    return this->_set_group(group_id);
}

bool Daemon::run()
{
    if (_lock_pid_file() == false)
        return false;
    pid_t pid = fork();
    if (pid < 0)
    {
        SIHD_LOG(error, "Daemon: fork failed: {}", os::last_error_str());
        return false;
    }
    else if (pid > 0)
        _exit(EXIT_SUCCESS);

    if (this->_handle_signals() == false)
        SIHD_LOG(error, "Daemon: could not install signal handlers");
    // process not killed once shell is exited
    pid_t sid = setsid();
    if (sid < 0)
    {
        SIHD_LOG(error, "Daemon: setsid failed: {}", os::last_error_str());
        _exit(1);
    }
    // second fork (cannot take a controlling terminal)
    if ((pid = fork()) < 0)
    {
        SIHD_LOG(error, "Daemon: second fork failed: {}", os::last_error_str());
        _exit(2);
    }

    if (pid > 0)
        _exit(EXIT_SUCCESS);
    if (_write_pid_file() == false)
    {
        SIHD_LOG(error, "Daemon: could not write pid file '{}'", _pid_file_path);
        _exit(4);
    }
    ::umask(_umask);
    if (chdir(_working_dir_path.c_str()) < 0)
    {
        SIHD_LOG(error, "Daemon: chdir failed: {}", os::last_error_str());
        _exit(3);
    }

    // a group alone, already held without root: nothing to change, and no right to call setgroups
    const bool group_held = !_user.valid() && !user::is_root() && runs_with_group(_group.native());
    if (_user.valid() || (_group_explicit && !group_held))
    {
        const user::UserId user_id = _user.valid() ? _user : user::effective_user();
        if (fchown(_pid_file_mutex.file().fd(), user_id.native(), _group.native()) != 0)
        {
            SIHD_LOG(warning, "Daemon: can't set pid file ownership to uid: {}", user_id.to_string());
        }
        // a daemon that keeps running as root after a requested drop is a privilege escalation
        auto dropped = user::drop_privileges(user_id, _group);
        if (!dropped)
        {
            SIHD_LOG(error,
                     "Daemon: cannot drop privileges to {}:{}: {}",
                     user_id.to_string(),
                     _group.to_string(),
                     dropped.error().message);
            _exit(4);
        }
    }
    close(STDIN_FILENO);
    close(STDOUT_FILENO);
    close(STDERR_FILENO);

    if (open("/dev/null", O_RDWR) == STDIN_FILENO)
    {
        if (dup2(STDIN_FILENO, STDOUT_FILENO) != STDOUT_FILENO)
            SIHD_LOG(warning, "Daemon: could not redirect stdout to /dev/null");
        if (dup2(STDIN_FILENO, STDERR_FILENO) != STDERR_FILENO)
            SIHD_LOG(warning, "Daemon: could not redirect stderr to /dev/null");
    }
    else
    {
        SIHD_LOG(warning, "Daemon: could not redirect stdin to /dev/null");
    }
    SIHD_LOG(info, "Daemon: started with pid: {}", getpid());
    return true;
}

#else

bool Daemon::set_user(const std::string &)
{
    SIHD_LOG(error, "Daemon: this platform cannot drop the process to another account");
    return false;
}

bool Daemon::set_user(const user::UserId &)
{
    SIHD_LOG(error, "Daemon: this platform cannot drop the process to another account");
    return false;
}

bool Daemon::set_group(const std::string &)
{
    SIHD_LOG(error, "Daemon: this platform cannot drop the process to another account");
    return false;
}

bool Daemon::set_group(const user::GroupId &)
{
    SIHD_LOG(error, "Daemon: this platform cannot drop the process to another account");
    return false;
}

bool Daemon::run()
{
    SIHD_LOG(error, "Daemon: not supported on this platform");
    return false;
}

#endif

} // namespace sihd::sys
