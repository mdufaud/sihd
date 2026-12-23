#include <cstring>

#include <sihd/ssh/SshChannel.hpp>
#include <sihd/ssh/SshSubsystemExec.hpp>
#include <sihd/ssh/utils.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Splitter.hpp>
#include <sihd/util/build.hpp>

#include "channel_output.hpp"

using namespace sihd::util;

namespace sihd::ssh
{

SIHD_LOGGER;

namespace
{

// a poll reads one small chunk per pipe; a full client window stops reading so the child blocks
constexpr int max_reads_per_poll = 32;

} // namespace

SshSubsystemExec::SshSubsystemExec(std::string_view command):
    _channel(nullptr),
    _command(command),
    _shell(build::is_windows ? "cmd.exe" : "/bin/sh"),
    _parse_mode(ParseMode::Shell),
    _fork_mode(true),
    _started(false),
    _exit_code(0),
    _has_pty(false),
    _winsize {}
{
    SIHD_UNEXPECTED_LOG(utils::init());
}

SshSubsystemExec::~SshSubsystemExec()
{
    if (_started)
        this->on_close();
    SIHD_UNEXPECTED_LOG(utils::finalize());
}

void SshSubsystemExec::set_shell(std::string_view shell)
{
    _shell = shell;
}

void SshSubsystemExec::set_fork_mode(bool enable)
{
    _fork_mode = enable;
}

void SshSubsystemExec::set_parse_mode(ParseMode mode)
{
    _parse_mode = mode;
}

void SshSubsystemExec::set_env(const std::string & name, const std::string & value)
{
    _env.emplace_back(name, value);
}

void SshSubsystemExec::set_working_directory(std::string_view path)
{
    _working_dir = path;
}

void SshSubsystemExec::set_max_pending_input(size_t size)
{
    _max_pending_input = size;
}

bool SshSubsystemExec::on_start(SshChannel *channel, bool has_pty, const WinSize & winsize)
{
    _channel = channel;
    _has_pty = has_pty;
    _winsize = winsize;

    SIHD_LOG(debug, "SshSubsystemExec: exec '{}' (fork={})", _command, _fork_mode);

    if (_fork_mode)
    {
        return start_process_mode();
    }
    else
    {
        return start_sync_mode();
    }
}

void SshSubsystemExec::configure_process_command()
{
    _process.clear_argv();
    if (_parse_mode == ParseMode::Shell)
    {
        _process.add_argv(_shell);
        _process.add_argv(build::is_windows ? "/c" : "-c");
        _process.add_argv(_command);
    }
    else
    {
        Splitter splitter;
        splitter.set_delimiter_spaces();
        splitter.set_escape_sequences_all();
        auto args = splitter.split(_command);
        _process.add_argv(args);
    }

    for (const auto & [name, value] : _env)
    {
        _process.env_set(name, value);
    }

    if (!_working_dir.empty())
    {
        _process.set_chdir(_working_dir);
    }
    // the child stdin is a pipe fed by on_data, never the server's own stdin
    _process.stdin_from(std::string());
}

bool SshSubsystemExec::start_sync_mode()
{
    configure_process_command();

    // Buffer child output; flushed to the channel on completion in on_close().
    _sync_out.clear();
    _sync_err.clear();
    _process.stdout_to(_sync_out);
    _process.stderr_to(_sync_err);

    auto executed = _process.execute();
    if (SIHD_UNEXPECTED_LOG(executed))
        return false;

    _started = true;
    SIHD_LOG(debug, "SshSubsystemExec: process started (buffered)");
    return true;
}

bool SshSubsystemExec::start_process_mode()
{
    configure_process_command();

    // the server session never blocks: what the client window refuses waits here
    _unsent_out.clear();
    _unsent_err.clear();
    _process.stdout_to(_unsent_out);
    _process.stderr_to(_unsent_err);

    auto executed = _process.execute();
    if (SIHD_UNEXPECTED_LOG(executed))
        return false;

    _started = true;
    SIHD_LOG(debug, "SshSubsystemExec: process started");
    return true;
}

bool SshSubsystemExec::accepts_data() const
{
    return _max_pending_input == 0 || _process.stdin_pending() < _max_pending_input;
}

int SshSubsystemExec::on_data(const void *data, size_t len)
{
    if (!_started)
        return 0;

    if (data == nullptr || len == 0)
        return 0;

    _process.stdin_from(std::string(static_cast<const char *>(data), len));
    return static_cast<int>(len);
}

void SshSubsystemExec::on_resize(const WinSize & winsize)
{
    _winsize = winsize;
}

void SshSubsystemExec::on_eof()
{
    SIHD_LOG(debug, "SshSubsystemExec: EOF from client");
    _process.stdin_close();
}

bool SshSubsystemExec::is_running() const
{
    if (!_started)
        return false;

    return _process.is_process_running() || _process.can_read_pipes() || !_unsent_out.empty() || !_unsent_err.empty()
           || !_sync_out.empty() || !_sync_err.empty();
}

bool SshSubsystemExec::forward_output()
{
    if (!_started)
        return false;

    bool forwarded = false;
    for (int i = 0; i < max_reads_per_poll; ++i)
    {
        this->flush_unsent();
        if (!this->all_sent() || !_process.read_pipes(0))
            break;
        forwarded = true;
    }
    this->flush_unsent();
    // with its pipes at end of file, nothing polls the child anymore: reap it here
    if (!_process.can_read_pipes())
        (void)_process.wait_no_hang();
    // a buffered exec sends its output once the child is done
    if (!_fork_mode && !_process.can_read_pipes() && !_process.is_process_running())
    {
        _unsent_out += _sync_out;
        _unsent_err += _sync_err;
        _sync_out.clear();
        _sync_err.clear();
        this->flush_unsent();
    }
    return forwarded;
}

void SshSubsystemExec::flush_unsent()
{
    if (_channel == nullptr)
        return;
    write_unsent(*_channel, _unsent_out);
    write_unsent_stderr(*_channel, _unsent_err);
}

bool SshSubsystemExec::all_sent() const
{
    return _unsent_out.empty() && _unsent_err.empty();
}

int SshSubsystemExec::on_close()
{
    SIHD_LOG(debug, "SshSubsystemExec: close");

    if (_started)
    {
        // terminate() drains remaining pipes (filling the sync buffers), then
        // waits/reaps the child.
        _process.terminate();
        _exit_code = static_cast<int>(_process.return_code());

        if (!_fork_mode && _channel)
        {
            if (!_sync_out.empty())
                _channel->write(ArrCharView(_sync_out.data(), _sync_out.size()));
            if (!_sync_err.empty())
                _channel->write_stderr(ArrCharView(_sync_err.data(), _sync_err.size()));
        }
    }

    _started = false;
    _channel = nullptr;

    return _exit_code;
}

const std::string & SshSubsystemExec::command() const
{
    return _command;
}

int SshSubsystemExec::stdout_fd() const
{
    return -1;
}

int SshSubsystemExec::stderr_fd() const
{
    return -1;
}

SshChannel *SshSubsystemExec::channel() const
{
    return _channel;
}

} // namespace sihd::ssh
