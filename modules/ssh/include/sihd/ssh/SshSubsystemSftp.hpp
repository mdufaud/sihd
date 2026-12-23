#ifndef __SIHD_SSH_SSHSUBSYSTEMSFTP_HPP__
#define __SIHD_SSH_SSHSUBSYSTEMSFTP_HPP__

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <sihd/ssh/ISshSubsystemHandler.hpp>
#include <sihd/sys/platform.hpp>

namespace sihd::ssh
{

class SshSession;

/**
 * SFTP subsystem handler.
 * Operates on real filesystem under set_root_path() with path traversal protection.
 */
class SshSubsystemSftp: public ISshSubsystemHandler
{
    public:
        struct SftpAttributes
        {
                std::string name;
                std::string longname; // ls -l format
                mode_t permissions;
                uid_t uid;
                gid_t gid;
                uint64_t size;
                uint64_t atime;
                uint64_t mtime;
                uint8_t type; // SSH_FILEXFER_TYPE_*
        };

        struct StatResult
        {
                bool success;
                uint32_t error_code; // SSH_FX_*
                SftpAttributes attrs;

                static StatResult ok(const SftpAttributes & attrs);
                static StatResult error(uint32_t code);
        };

        struct ReaddirResult
        {
                bool success;
                bool eof; // No more entries
                uint32_t error_code;
                std::vector<SftpAttributes> entries;

                static ReaddirResult ok(std::vector<SftpAttributes> entries, bool eof = false);
                static ReaddirResult end();
                static ReaddirResult error(uint32_t code);
        };

        struct ReadResult
        {
                bool success;
                bool eof;
                uint32_t error_code;
                std::vector<char> data;

                static ReadResult ok(std::vector<char> data);
                static ReadResult end();
                static ReadResult error(uint32_t code);
        };

        struct OpResult
        {
                bool success;
                uint32_t error_code;
                std::string message;

                static OpResult ok();
                static OpResult error(uint32_t code, const std::string & msg = "");
        };

        static constexpr size_t default_max_open_handles = 256;

        SshSubsystemSftp();
        ~SshSubsystemSftp() override;

        void set_root_path(std::string_view path);
        // false by default: a change of owner is refused with a permission denied
        void set_allow_chown(bool active);
        // files and directories open at once; 0 means no limit
        void set_max_open_handles(size_t count);

        bool on_start(SshChannel *channel, bool has_pty, const WinSize & winsize) override;
        int on_data(const void *data, size_t len) override;
        void on_resize(const WinSize & winsize) override;
        void on_eof() override;
        int on_close() override;

        int stdout_fd() const override;
        int stderr_fd() const override;
        SshChannel *channel() const override;
        bool is_running() const override;
        bool forward_output() override;

        // SFTP manages its own channel I/O via sftp_get_client_message
        bool manages_channel_io() const override;

    private:
        struct Impl;
        std::unique_ptr<Impl> _impl_ptr;
};

} // namespace sihd::ssh

#endif
