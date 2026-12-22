#ifndef __SIHD_SSH_SSHSESSION_HPP__
#define __SIHD_SSH_SSHSESSION_HPP__

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include <sihd/ssh/Sftp.hpp>
#include <sihd/ssh/SshChannel.hpp>
#include <sihd/ssh/SshCommand.hpp>
#include <sihd/ssh/SshKey.hpp>
#include <sihd/ssh/SshShell.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/ZStringView.hpp>

namespace sihd::ssh
{

class SshSession
{
    public:
        SshSession();
        // Constructor for server-side sessions (wraps an accepted session)
        SshSession(void *session);
        virtual ~SshSession();

        sihd::util::Result<void> new_session();

        sihd::util::Result<void> set_user(sihd::util::ZStringView user);
        sihd::util::Result<void> set_host(sihd::util::ZStringView host);
        sihd::util::Result<void> set_port(int port);
        // 0=none, 1=warnings, 2=protocol, 3=packet, 4=functions
        sihd::util::Result<void> set_verbosity(int verbosity);
        void set_blocking(bool active);
        // When disabled, libssh ignores ~/.ssh/config and system ssh_config
        // (ProxyCommand/ProxyJump, etc). libssh default is enabled.
        sihd::util::Result<void> set_process_config(bool enable);
        // directory of config, known_hosts and of the keys auth_key_auto tries first
        sihd::util::Result<void> set_ssh_dir(sihd::util::ZStringView path);
        // true lets check_hostkey accept a host absent from known_hosts, with a warning; a changed key stays refused
        void set_accept_unknown_host(bool active);
        // Bound connect/handshake/blocking ops (seconds). Applied by default in
        // new_session(); pass <= 0 to disable (block indefinitely).
        sihd::util::Result<void> set_timeout(int seconds);

        static constexpr int default_timeout_sec = 10;

        sihd::util::Result<void> connect();
        bool connected();

        struct ConnectOptions
        {
                std::string user;
                std::string host;
                int port = 22;
                // 0=none, 1=warnings, 2=protocol, 3=packet, 4=functions
                int verbosity = 0;
                // false: ignore ~/.ssh/config + system ssh_config (ProxyCommand, etc)
                bool process_config = true;
                // Connect/handshake timeout (seconds); <= 0 blocks indefinitely
                int timeout_sec = default_timeout_sec;
                // see set_accept_unknown_host
                bool accept_unknown_host = false;
        };
        sihd::util::Result<void> fast_connect(const ConnectOptions & options);

        // permission_denied for an unknown host: update_known_hosts records its key once checked
        sihd::util::Result<void> check_hostkey();

        struct AuthMethods
        {
                AuthMethods(int m);

                bool unknown() const;
                bool none() const;
                bool password() const;
                bool public_key() const;
                bool host_based() const;
                bool interactive() const;
                bool gss_api() const;

                std::string str() const;

                int methods;
        };
        AuthMethods auth_methods();

        struct AuthState
        {
                AuthState(int st);

                bool error() const;
                bool denied() const;
                bool partial() const;
                bool success() const;
                bool again() const;

                const char *str() const;

                int status;
        };
        AuthState auth_none();
        AuthState auth_agent();
        AuthState auth_gssapi();
        AuthState auth_password(sihd::util::ZStringView password);
        AuthState auth_key(const SshKey & private_key);
        AuthState auth_key_file(const std::string & private_key_path, const char *passphrase = nullptr);
        AuthState auth_key_try(const SshKey & public_key);
        AuthState auth_key_try_file(const std::string & public_key_path);
        AuthState auth_key_auto(const char *passphrase = nullptr);
        AuthState auth_interactive_keyboard();

        void disconnect();
        void silent_disconnect();
        void delete_session();

        sihd::util::Result<void> update_known_hosts();
        sihd::util::Result<void> known_hosts(std::string & hosts);

        sihd::util::Result<void> make_channel(SshChannel & channel);
        sihd::util::Result<void> make_channel_session(SshChannel & channel);

        SshCommand make_command();
        SshShell make_shell();
        Sftp make_sftp();

        std::string get_banner();

        void *session() const;

        void set_userdata(void *userdata);
        void *userdata() const;

    private:
        sihd::util::Result<void> _check_unknown_host(const uint8_t *hash, size_t hash_len) const;

        struct Impl;
        std::unique_ptr<Impl> _impl_ptr;
};

} // namespace sihd::ssh

#endif