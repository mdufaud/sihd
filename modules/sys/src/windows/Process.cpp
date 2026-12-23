#include <winsock2.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <stdexcept>

#include <sihd/sys/File.hpp>

#ifndef SIHD_PROCESS_READ_BUFFER_SIZE
# define SIHD_PROCESS_READ_BUFFER_SIZE 2048
#endif

#ifndef SIHD_PROCESS_OUTPUT_FILE_DEFAULT_MODE
# define SIHD_PROCESS_OUTPUT_FILE_DEFAULT_MODE 0740
#endif

#include <sihd/sys/Process.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Clocks.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/Timestamp.hpp>
#include <sihd/util/container.hpp>
#include <sihd/util/time.hpp>

#include "internal/command_line.hpp"
#include "internal/environment.hpp"

namespace sihd::sys
{

using enum sihd::util::ErrorCode;
using namespace sihd::util;

SIHD_LOGGER;

/**
 * Functions helper
 */

namespace
{

constexpr int default_pipe_capacity = 65536;

void safe_close(HANDLE & fd)
{
    if (fd == nullptr)
        return;
    if (!CloseHandle(fd))
    {
        SIHD_LOG(error, "Process: could not close fd: {}", os::last_error_str());
    }
    else
    {
        fd = nullptr;
    }
}

std::pair<HANDLE, HANDLE> make_pipe()
{
    HANDLE rd;
    HANDLE rw;
    SECURITY_ATTRIBUTES saAttr;

    // never inheritable: a child gets duplicates made at spawn; read end non-blocking
    saAttr.nLength = sizeof(SECURITY_ATTRIBUTES);
    saAttr.bInheritHandle = FALSE;
    saAttr.lpSecurityDescriptor = NULL;

    if (!CreatePipe(&rd, &rw, &saAttr, 0))
        throw std::runtime_error("Cannot make pipe: CreatePipe");

    DWORD mode = PIPE_NOWAIT;
    if (!SetNamedPipeHandleState(rd, &mode, NULL, NULL))
    {
        CloseHandle(rd);
        CloseHandle(rw);
        throw std::runtime_error("Cannot make pipe: SetNamedPipeHandleState");
    }

    return std::make_pair(rd, rw);
}

// the read end is non-blocking by default; a child that reads it as its stdin needs it blocking
void make_read_blocking(HANDLE fd_read)
{
    DWORD mode = PIPE_WAIT;
    SetNamedPipeHandleState(fd_read, &mode, NULL, NULL);
}

void make_write_nonblocking(HANDLE fd_write)
{
    DWORD mode = PIPE_NOWAIT;
    SetNamedPipeHandleState(fd_write, &mode, NULL, NULL);
}

// nullptr without a source. INVALID_HANDLE_VALUE is also the pseudo handle of the current process
HANDLE inheritable_duplicate(HANDLE source, std::vector<HANDLE> & duplicates)
{
    if (source == nullptr || source == INVALID_HANDLE_VALUE)
        return nullptr;

    const HANDLE self = GetCurrentProcess();
    HANDLE duplicate = nullptr;
    if (DuplicateHandle(self, source, self, &duplicate, 0, TRUE, DUPLICATE_SAME_ACCESS) == 0)
        return nullptr;
    duplicates.emplace_back(duplicate);
    return duplicate;
}

bool read_pipe_into_callback(HANDLE fd, std::function<void(std::string_view)> fun)
{
    DWORD total_bytes_avail;
    DWORD bytes_left;

    if (!PeekNamedPipe(fd, NULL, 0, NULL, &total_bytes_avail, &bytes_left))
        return false;
    if (total_bytes_avail <= 0)
        return false;

    char buffer[SIHD_PROCESS_READ_BUFFER_SIZE + 1];
    DWORD read;
    BOOL success = ReadFile(fd, &buffer, SIHD_PROCESS_READ_BUFFER_SIZE, &read, NULL);
    if (success)
    {
        buffer[read] = 0;
        fun(std::string_view {buffer, (size_t)read});
    }
    return success;
}

bool read_pipe_into_file(HANDLE fd, const std::string & path, bool append)
{
    File file(path, append ? "a" : "w");

    if (!file.is_open())
        return false;

    return read_pipe_into_callback(fd, [&file](std::string_view buffer) {
        SIHD_UNEXPECTED_LOG(file.write(buffer.data(), buffer.size()));
    });
}

} // namespace

/**
 * Wrapper PIPE
 */

namespace
{

enum FileDescAction
{
    None,
    File,
    FileAppend,
    Close,
};

struct StdFdWrapper
{
        HANDLE fd_read = nullptr;
        HANDLE fd_write = nullptr;
        FileDescAction action = None;
        std::function<void(std::string_view)> fun;
        std::string path;
        std::string pending;
        bool close_after_flush = false;

        void add_pipe();
        bool has_reader() const
        {
            return this->fd_read != nullptr && (this->action == File || this->action == FileAppend || this->fun);
        }
        bool process_read_pipe();
        bool flush_pending();

        void close();
        void redirect_to(std::function<void(std::string_view)> && fun);
        void redirect_to(std::string & output);
        void redirect_to(Process::FileDescType fd);
        bool redirect_to_file(const std::string & path, bool append, mode_t open_mode);
        void reset();
        void zero_fd_read();
};

void StdFdWrapper::zero_fd_read()
{
    this->fd_read = nullptr;
}

void StdFdWrapper::add_pipe()
{
    if (this->fd_write != nullptr)
        return;
    auto [fd_read, fd_write] = make_pipe();
    this->fd_read = fd_read;
    this->fd_write = fd_write;
}

bool StdFdWrapper::process_read_pipe()
{
    if (this->fd_read == nullptr)
        return true;
    DWORD available = 0;
    // an emptied pipe whose writers are all closed: end of file
    if (!PeekNamedPipe(this->fd_read, NULL, 0, NULL, &available, NULL) && GetLastError() == ERROR_BROKEN_PIPE)
    {
        safe_close(this->fd_read);
        return false;
    }
    if (this->action == File || this->action == FileAppend)
        return read_pipe_into_file(this->fd_read, this->path, this->action == FileAppend);
    else if (this->fun)
        return read_pipe_into_callback(this->fd_read, this->fun);
    return true;
}

// false when the reader is gone, the input is dropped
bool StdFdWrapper::flush_pending()
{
    // a non-blocking write larger than the free pipe space may take nothing: stay below the default buffer
    constexpr size_t chunk_size = 4096;
    while (!this->pending.empty())
    {
        DWORD written = 0;
        const DWORD size = static_cast<DWORD>(std::min(this->pending.size(), chunk_size));
        if (!WriteFile(this->fd_write, this->pending.data(), size, &written, NULL))
        {
            this->pending.clear();
            return false;
        }
        if (written == 0)
            return true;
        this->pending.erase(0, written);
    }
    return true;
}

void StdFdWrapper::reset()
{
    this->action = None;
    this->fun = nullptr;
    this->path.clear();
    this->pending.clear();
    this->close_after_flush = false;
}

void StdFdWrapper::close()
{
    this->action = Close;
    safe_close(this->fd_read);
    safe_close(this->fd_write);
    this->fun = nullptr;
}

void StdFdWrapper::redirect_to(std::function<void(std::string_view)> && fun)
{
    this->add_pipe();
    this->fun = std::move(fun);
}

void StdFdWrapper::redirect_to(std::string & output)
{
    this->add_pipe();
    this->fun = [&output](std::string_view buffer) {
        output.append(buffer);
    };
}

void StdFdWrapper::redirect_to(Process::FileDescType fd)
{
    this->fun = nullptr;
    this->fd_write = fd;
}

bool StdFdWrapper::redirect_to_file(const std::string & path, bool append, mode_t open_mode)
{
#pragma message("TODO CreateFile permissions in windows")
    (void)open_mode;
    this->fun = nullptr;
    // FILE_APPEND_DATA alone: every write goes to the end of the file
    HANDLE handle = CreateFile(path.c_str(),
                               append ? FILE_APPEND_DATA : GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr,
                               (append ? OPEN_ALWAYS : CREATE_ALWAYS),
                               FILE_ATTRIBUTE_NORMAL,
                               NULL);
    if (handle == INVALID_HANDLE_VALUE)
    {
        SIHD_LOG(error, "Process: could not open output file: {}", path);
        return false;
    }
    this->fd_write = handle;
    this->action = append ? FileAppend : File;
    return true;
}

struct PipeWrapper
{
        StdFdWrapper std_in;
        StdFdWrapper std_out;
        StdFdWrapper std_err;

        void reset();
        bool read_output();
};

bool PipeWrapper::read_output()
{
    const bool read_stdout = std_out.has_reader() && std_out.process_read_pipe();
    const bool read_stderr = std_err.has_reader() && std_err.process_read_pipe();
    return read_stdout || read_stderr;
}

void PipeWrapper::reset()
{
    std_in.reset();
    std_out.reset();
    std_err.reset();
}

void flush_stdin(StdFdWrapper & std_in)
{
    if (std_in.fd_write == nullptr)
        return;
    const bool reader_alive = std_in.flush_pending();
    if (!reader_alive || (std_in.pending.empty() && std_in.close_after_flush))
        safe_close(std_in.fd_write);
}

struct ProcessWatcher
{
        std::mutex mutex;
        DWORD code;
        bool exited;
        PROCESS_INFORMATION procinfo;

        void reset();
        void watch(const PROCESS_INFORMATION & child);
        bool has_terminated();
        bool check_status(int options);
        Process::ReturnCodeType return_code();
};

bool ProcessWatcher::check_status(int options)
{
    HANDLE process = nullptr;
    {
        std::lock_guard lock(this->mutex);
        if (this->exited)
            return true;
        // waits on a private duplicate: holding the mutex while waiting starves concurrent waiters (stop vs on_start)
        const HANDLE self = GetCurrentProcess();
        if (DuplicateHandle(self, this->procinfo.hProcess, self, &process, SYNCHRONIZE, FALSE, 0) == 0)
            return false;
    }
    const DWORD timeout_ms = options == 0 ? INFINITE : options;
    const DWORD result = WaitForSingleObject(process, timeout_ms);
    CloseHandle(process);
    if (result == WAIT_TIMEOUT)
        return true;
    if (result != WAIT_OBJECT_0)
        return false;

    std::lock_guard lock(this->mutex);
    if (this->exited)
        return true;
    if (GetExitCodeProcess(this->procinfo.hProcess, &this->code) == 0)
        return false;
    this->exited = true;

    if (this->procinfo.hProcess != nullptr)
        CloseHandle(this->procinfo.hProcess);
    this->procinfo.hProcess = nullptr;

    if (this->procinfo.hThread != nullptr)
        CloseHandle(this->procinfo.hThread);
    this->procinfo.hThread = nullptr;
    return true;
}

bool ProcessWatcher::has_terminated()
{
    std::lock_guard lock(this->mutex);
    return this->exited;
}

void ProcessWatcher::reset()
{
    this->code = -1;
    this->exited = false;
    if (this->procinfo.hProcess != nullptr)
        CloseHandle(this->procinfo.hProcess);
    if (this->procinfo.hThread != nullptr)
        CloseHandle(this->procinfo.hThread);
    ZeroMemory(&this->procinfo, sizeof(PROCESS_INFORMATION));
}

void ProcessWatcher::watch(const PROCESS_INFORMATION & child)
{
    std::lock_guard lock(this->mutex);
    this->reset();
    this->procinfo = child;
}

Process::ReturnCodeType ProcessWatcher::return_code()
{
    return this->exited ? this->code : -1;
}

} // namespace

struct Process::Impl
{
        PipeWrapper pipe;
        ProcessWatcher process_watcher;
        // stdin is fed from the caller's thread while the service loop flushes it
        std::mutex stdin_mutex;
};

Process::Process()
{
    _impl = std::make_unique<Impl>();
    _impl->pipe.reset();
    _impl->process_watcher.reset();

    _started.store(false);
    _executing = false;
    _force_fork = false;
    _close_stdin_after_exec = false;
    _poll.set_timeout(5);
    _poll.add_observer(this);
    _poll.set_service_wait_stop(true);

    this->open_mode = SIHD_PROCESS_OUTPUT_FILE_DEFAULT_MODE;

    this->clear();
}

Process::Process(std::function<int()> fun): Process()
{
    _fun_to_execute = fun;
}

Process::Process(std::span<const std::string> args): Process()
{
    _argv = std::vector<std::string>(args.begin(), args.end());
}

Process::Process(std::span<std::string_view> args): Process()
{
    _argv = std::vector<std::string>(args.begin(), args.end());
}

Process::Process(std::initializer_list<std::string_view> args): Process()
{
    _argv = std::vector<std::string>(args.begin(), args.end());
}

Process::Process(std::span<const char *> args): Process()
{
    _argv.reserve(args.size() + 1);
    for (const char *arg : args)
        _argv.emplace_back(arg);
}

Process::~Process()
{
    this->terminate();
    if (this->is_running())
    {
        this->stop();
        this->service_wait_stop();
    }
}

void Process::reset_proc()
{
    this->terminate();

    _impl->process_watcher.reset();
    _started.store(false);
}

void Process::clear()
{
    _env = Environment::from_current();
    this->reset_proc();
    _impl->pipe.reset();
}

Process & Process::stdin_close()
{
    std::lock_guard lock(_impl->stdin_mutex);
    StdFdWrapper & std_in = _impl->pipe.std_in;
    if (this->is_process_running() && !std_in.pending.empty())
        std_in.close_after_flush = true;
    else
        std_in.close();
    return *this;
}

Process & Process::stdin_from(const std::string & input)
{
    std::lock_guard lock(_impl->stdin_mutex);
    StdFdWrapper & std_in = _impl->pipe.std_in;
    // a running child whose stdin is closed never reads again
    if (std_in.fd_write == nullptr && this->is_process_running())
        return *this;
    if (std_in.fd_write == nullptr)
    {
        std_in.add_pipe();
        // child reads this end as its stdin: it must be blocking (the parent keeps the write end)
        make_read_blocking(std_in.fd_read);
        make_write_nonblocking(std_in.fd_write);
    }
    std_in.pending += input;
    if (this->is_process_running())
        flush_stdin(std_in);
    return *this;
}

Process & Process::stdin_from(FileDescType fd)
{
    this->_check_stdin_replaceable();
    std::lock_guard lock(_impl->stdin_mutex);
    StdFdWrapper & std_in = _impl->pipe.std_in;
    // the replaced pipe would leak its child end and swallow the pending input
    safe_close(std_in.fd_read);
    safe_close(std_in.fd_write);
    std_in.pending.clear();
    std_in.fd_read = fd;
    return *this;
}

bool Process::stdin_from_file(const std::string & path)
{
    this->_check_stdin_replaceable();
    HANDLE handle = CreateFile(path.c_str(),
                               GENERIC_READ,
                               FILE_SHARE_READ,
                               nullptr,
                               OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL,
                               NULL);
    if (handle == INVALID_HANDLE_VALUE)
    {
        SIHD_LOG(error, "Process: could not open file input: {}", path);
        return false;
    }
    this->stdin_from(handle);
    return true;
}

Process & Process::stdout_close()
{
    _impl->pipe.std_out.close();
    return *this;
}

Process & Process::stdout_to(std::function<void(std::string_view)> fun)
{
    _impl->pipe.std_out.redirect_to(std::move(fun));
    return *this;
}

Process & Process::stdout_to(std::string & output)
{
    _impl->pipe.std_out.redirect_to(output);
    return *this;
}

Process & Process::stdout_to(FileDescType fd)
{
    _impl->pipe.std_out.redirect_to(fd);
    return *this;
}

Process & Process::stdout_to(Process & proc)
{
    _impl->pipe.std_out.add_pipe();
    // child writes the write end, proc reads the read end as stdin: read end blocking
    make_read_blocking(_impl->pipe.std_out.fd_read);
    proc.stdin_from(_impl->pipe.std_out.fd_read);
    _impl->pipe.std_out.zero_fd_read();
    return *this;
}

bool Process::stdout_to_file(const std::string & path, bool append)
{
    return _impl->pipe.std_out.redirect_to_file(path, append, this->open_mode);
}

Process & Process::stderr_close()
{
    _impl->pipe.std_err.close();
    return *this;
}

Process & Process::stderr_to(std::function<void(std::string_view)> fun)
{
    _impl->pipe.std_err.redirect_to(std::move(fun));
    return *this;
}

Process & Process::stderr_to(std::string & output)
{
    _impl->pipe.std_err.redirect_to(output);
    return *this;
}

Process & Process::stderr_to(FileDescType fd)
{
    _impl->pipe.std_err.redirect_to(fd);
    return *this;
}

Process & Process::stderr_to(Process & proc)
{
    _impl->pipe.std_err.add_pipe();
    // child writes the write end, proc reads the read end as stdin: read end blocking
    make_read_blocking(_impl->pipe.std_err.fd_read);
    proc.stdin_from(_impl->pipe.std_err.fd_read);
    _impl->pipe.std_err.zero_fd_read();
    return *this;
}

bool Process::stderr_to_file(const std::string & path, bool append)
{
    return _impl->pipe.std_err.redirect_to_file(path, append, this->open_mode);
}

Result<void> Process::_do_fork(const std::vector<const char *> &)
{
    return std::unexpected(Error(ErrorCode::not_supported, "no fork on this platform"));
}

Result<void> Process::_do_spawn(const std::vector<const char *> &)
{
    return std::unexpected(Error(ErrorCode::not_supported, "no spawn on this platform"));
}

Result<void> Process::_do_child_process(const std::vector<const char *> & argv)
{
    if (_fun_to_execute)
        return std::unexpected(Error(ErrorCode::not_supported, "set_function is not supported on windows (no fork)"));

    std::vector<std::string_view> arguments;
    for (const char *arg : argv)
    {
        if (arg == nullptr)
            break;
        arguments.emplace_back(arg);
    }
    auto program = internal::program_path(arguments.front());
    SIHD_UNEXPECTED_RETURN(program);

    // only the duplicates made here are inheritable, and the handle list gives them to this child only
    std::vector<HANDLE> inherited;
    Defer close_inherited([&inherited] {
        for (HANDLE handle : inherited)
            CloseHandle(handle);
    });
    STARTUPINFOEXA start_info;
    ZeroMemory(&start_info, sizeof(start_info));
    start_info.StartupInfo.cb = sizeof(start_info);
    start_info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;

    const std::array<std::pair<HANDLE, HANDLE *>, 3> streams {{
        {_impl->pipe.std_in.fd_read, &start_info.StartupInfo.hStdInput},
        {_impl->pipe.std_out.fd_write, &start_info.StartupInfo.hStdOutput},
        {_impl->pipe.std_err.fd_write, &start_info.StartupInfo.hStdError},
    }};
    const std::array<FileDescAction, 3> actions {_impl->pipe.std_in.action,
                                                 _impl->pipe.std_out.action,
                                                 _impl->pipe.std_err.action};
    constexpr std::array<DWORD, 3> parent_streams {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    for (size_t i = 0; i < streams.size(); ++i)
    {
        const auto & [redirected, target] = streams[i];
        if (redirected != nullptr)
        {
            *target = inheritable_duplicate(redirected, inherited);
            if (*target == nullptr)
                return std::unexpected(
                    Error(io_error, "could not give a handle to the child: {}", os::last_error_str()));
        }
        else if (actions[i] != Close)
            *target = inheritable_duplicate(GetStdHandle(parent_streams[i]), inherited);
    }

    std::vector<char> attributes;
    if (!inherited.empty())
    {
        SIZE_T attributes_size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attributes_size);
        attributes.resize(attributes_size);
        const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
        if (InitializeProcThreadAttributeList(list, 1, 0, &attributes_size) == 0)
            return std::unexpected(Error(io_error, "{}", os::last_error_str()));
        start_info.lpAttributeList = list;
    }
    Defer delete_attributes([&start_info] {
        if (start_info.lpAttributeList != nullptr)
            DeleteProcThreadAttributeList(start_info.lpAttributeList);
    });
    if (start_info.lpAttributeList != nullptr
        && UpdateProcThreadAttribute(start_info.lpAttributeList,
                                     0,
                                     PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                     inherited.data(),
                                     inherited.size() * sizeof(HANDLE),
                                     nullptr,
                                     nullptr)
               == 0)
        return std::unexpected(Error(io_error, "{}", os::last_error_str()));

    std::string cmd_line = internal::command_line(arguments);
    const std::string env_block = internal::to_windows_block(_env);

    PROCESS_INFORMATION procinfo;
    ZeroMemory(&procinfo, sizeof(PROCESS_INFORMATION));
    const BOOL success = CreateProcessA(program->c_str(),
                                        cmd_line.data(),
                                        nullptr,
                                        nullptr,
                                        inherited.empty() ? FALSE : TRUE,
                                        EXTENDED_STARTUPINFO_PRESENT,
                                        env_block.empty() ? nullptr : const_cast<char *>(env_block.data()),
                                        _chdir.empty() ? nullptr : _chdir.data(),
                                        &start_info.StartupInfo,
                                        &procinfo);

    if (!success)
        return std::unexpected(Error(ErrorCode::io_error, "{}", os::last_error_str()));
    _impl->process_watcher.watch(procinfo);
    return {};
}

Result<void> Process::_do_execute(const std::vector<const char *> & argv)
{
    return this->_do_child_process(argv);
}

Result<void> Process::execute()
{
    if (this->is_process_running() || _executing.exchange(true) == true)
    {
        _executing.store(false);
        return std::unexpected(Error(ErrorCode::not_initialized, "process already running or executing"));
    }

    Defer defer([this] { _executing.store(false); });

    if (!_fun_to_execute && _argv.size() == 0)
        return std::unexpected(Error(ErrorCode::invalid_argument, "could not run process with no arguments"));

    std::vector<const char *> c_argv;
    c_argv.reserve(_argv.size() + 1);
    for (const std::string & arg : _argv)
    {
        c_argv.emplace_back(arg.c_str());
    }
    c_argv.emplace_back(nullptr);

    // a failed execution must not show the result of the previous child
    _impl->process_watcher.watch({});
    auto executed = this->_do_execute(c_argv);
    // the child ends belong to the child, whether it started or not
    safe_close(_impl->pipe.std_in.fd_read);
    safe_close(_impl->pipe.std_out.fd_write);
    safe_close(_impl->pipe.std_err.fd_write);
    if (executed)
        this->_apply_child_policy();

    {
        std::lock_guard lock(_impl->stdin_mutex);
        StdFdWrapper & std_in = _impl->pipe.std_in;
        std_in.close_after_flush = _close_stdin_after_exec;
        if (executed)
            flush_stdin(std_in);
        else if (_close_stdin_after_exec)
            safe_close(std_in.fd_write);
    }

    _started.store(executed.has_value());
    if (!executed)
        return executed;
    return {};
}

DWORD Process::pid() const
{
    return _impl->process_watcher.procinfo.dwProcessId;
}

HANDLE Process::process() const
{
    return _impl->process_watcher.procinfo.hProcess;
}

bool Process::wait_process_end(Duration nano_duration)
{
    return _waitable.wait_for(nano_duration, [this] { return this->is_process_running() == false; });
}

size_t Process::stdin_pending() const
{
    std::lock_guard lock(_impl->stdin_mutex);
    return _impl->pipe.std_in.pending.size();
}

bool Process::can_read_pipes() const
{
    if (_impl->pipe.std_in.fd_read != nullptr || _impl->pipe.std_out.fd_read != nullptr
        || _impl->pipe.std_err.fd_read != nullptr)
        return true;
    std::lock_guard lock(_impl->stdin_mutex);
    return !_impl->pipe.std_in.pending.empty();
}

bool Process::read_pipes(int milliseconds_timeout)
{
    if (this->can_read_pipes() == false)
        return false;
    SteadyClock clock;
    const Timestamp begin = clock.now();
    const Duration timeout = Duration(time::milliseconds(milliseconds_timeout));
    bool timed_out = false;
    while (!timed_out)
    {
        {
            std::lock_guard lock(_impl->stdin_mutex);
            flush_stdin(_impl->pipe.std_in);
        }
        if (_impl->pipe.read_output())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        timed_out = (clock.now() - begin) >= timeout;
    }
    // like the unix poll timeout: nothing to read, reap a finished child
    if (this->is_process_running())
        (void)this->wait_no_hang();
    return _impl->pipe.read_output();
}

bool Process::terminate()
{
    // a read takes one chunk per pipe: drain the default 64 KiB pipe a finished child may have filled
    int polls = default_pipe_capacity / SIHD_PROCESS_READ_BUFFER_SIZE;
    while (polls-- > 0 && this->read_pipes())
        ;

    {
        std::lock_guard lock(_impl->stdin_mutex);
        _impl->pipe.std_in.pending.clear();
        safe_close(_impl->pipe.std_in.fd_write);
    }

    // stop the poller before closing the read ends: its thread may be reading them
    _poll.stop();
    _poll.clear_fds();

    safe_close(_impl->pipe.std_out.fd_read);
    safe_close(_impl->pipe.std_err.fd_read);

    int tries = 3;
    while (this->is_process_running() && tries > 0)
    {
        (void)this->wait_no_hang();
        if (this->is_process_running() == false)
            break;
        --tries;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    if (this->is_process_running())
    {
        (void)this->kill();
        (void)this->wait();
    }

    return this->is_process_running() == false;
}

Result<void> Process::kill(int sig)
{
    if (this->is_process_running() == false)
        return std::unexpected(Error(ErrorCode::not_initialized, "process is not running"));
    // own the process handle: kill it with a POSIX-like code so return_code() matches unix
    (void)sig;
    if (TerminateProcess(_impl->process_watcher.procinfo.hProcess, failure_return_code) == 0)
        return std::unexpected(Error(ErrorCode::io_error, "could not kill: {}", os::last_error_str()));
    return {};
}

void Process::handle(Poll *poll)
{
    (void)poll;
}

bool Process::on_start()
{
    auto executed = this->execute();
    if (SIHD_UNEXPECTED_LOG(executed))
        return false;

    this->service_set_ready();
    // exits when the child terminates or on_stop's reset_proc kills it, like the unix poll loop in handle()
    while (this->is_running() && this->is_process_running())
    {
        constexpr DWORD timeout_ms = 50;
        this->read_pipes(timeout_ms);
        (void)this->wait_no_hang();
    }

    return true;
}

bool Process::on_stop()
{
    this->reset_proc();
    return true;
}

bool Process::is_process_running() const
{
    return _started.load();
}

Result<bool> Process::wait_no_hang()
{
    constexpr DWORD timeout_ms = 5;
    return this->wait(timeout_ms);
}

Result<bool> Process::wait(int options)
{
    if (this->is_process_running() == false)
        return false;
    if (_impl->process_watcher.check_status(options) == false)
        return std::unexpected(Error(io_error, "wait: {}", os::last_error_str()));
    const bool terminated = _impl->process_watcher.has_terminated();
    if (terminated)
    {
        auto guard = _waitable.guard();
        _started.store(false);
        _waitable.notify_all();
    }
    return terminated;
}

Process::ReturnCodeType Process::return_code() const
{
    return _impl->process_watcher.return_code();
}

bool Process::has_terminated() const
{
    return _impl->process_watcher.has_terminated();
}

Result<bool> Process::wait_exit(int options)
{
    return this->wait(options);
}

Result<bool> Process::wait_any(int options)
{
    return this->wait(options);
}

bool Process::has_exited() const
{
    return _impl->process_watcher.has_terminated();
}

} // namespace sihd::sys
