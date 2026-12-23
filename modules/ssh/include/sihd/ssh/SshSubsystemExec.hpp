#ifndef __SIHD_SSH_SSHSUBSYSTEMEXEC_HPP__
#define __SIHD_SSH_SSHSUBSYSTEMEXEC_HPP__

#include <string>
#include <vector>

#include <sihd/ssh/ISshSubsystemHandler.hpp>
#include <sihd/sys/Process.hpp>

namespace sihd::ssh
{

/**
 * SSH exec subsystem - executes system commands.
 *
 * Modes:
 * - Fork (default): spawn child process, async, forward output via forward_output()
 * - Synchronous: runs to completion in on_start(), sends output and closes
 *
 * Parse modes:
 * - Shell (default): "/bin/sh -c command" (or "cmd.exe /c command" on Windows)
 * - Direct: splits command and runs without shell
 */
class SshSubsystemExec: public ISshSubsystemHandler
{
    public:
        enum class ParseMode
        {
            Shell,
            Direct
        };

        static constexpr size_t default_max_pending_input = 1024 * 1024;

        explicit SshSubsystemExec(std::string_view command);
        ~SshSubsystemExec() override;

        void set_shell(std::string_view shell);
        void set_fork_mode(bool enable);
        void set_parse_mode(ParseMode mode);
        void set_env(const std::string & name, const std::string & value);
        void set_working_directory(std::string_view path);
        // input not read yet past which the client waits; 0 means no limit
        void set_max_pending_input(size_t size);

        const std::string & command() const;

        bool on_start(SshChannel *channel, bool has_pty, const WinSize & winsize) override;
        bool accepts_data() const override;
        int on_data(const void *data, size_t len) override;
        void on_resize(const WinSize & winsize) override;
        void on_eof() override;
        int on_close() override;

        int stdout_fd() const override;
        int stderr_fd() const override;
        SshChannel *channel() const override;
        bool is_running() const override;
        bool forward_output() override;

    private:
        void configure_process_command();
        bool start_process_mode();
        bool start_sync_mode();
        void flush_unsent();
        bool all_sent() const;

        SshChannel *_channel;
        std::string _command;
        std::string _shell;
        std::string _working_dir;
        size_t _max_pending_input = default_max_pending_input;
        ParseMode _parse_mode;
        bool _fork_mode;
        bool _started;
        int _exit_code;
        bool _has_pty;
        WinSize _winsize;

        std::vector<std::pair<std::string, std::string>> _env;

        // Buffered output for sync (non-fork) mode, flushed on completion
        std::string _sync_out;
        std::string _sync_err;
        std::string _unsent_out;
        std::string _unsent_err;

        sihd::sys::Process _process;
};

} // namespace sihd::ssh

#endif
