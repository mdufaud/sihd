#ifndef __SIHD_SSH_SSHSERVER_HPP__
#define __SIHD_SSH_SSHSERVER_HPP__

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <string_view>

#include <sihd/util/ABlockingService.hpp>
#include <sihd/util/Configurable.hpp>
#include <sihd/util/Duration.hpp>
#include <sihd/util/Named.hpp>
#include <sihd/util/Result.hpp>

namespace sihd::ssh
{

class ISshServerHandler;

class SshServer: public sihd::util::Named,
                 public sihd::util::Configurable,
                 public sihd::util::ABlockingService

{
    public:
        SshServer(const std::string & name, sihd::util::Node *parent = nullptr);
        virtual ~SshServer();

        static constexpr int default_kex_timeout_sec = 10;
        static constexpr sihd::util::Duration default_auth_timeout = std::chrono::seconds(30);
        static constexpr size_t default_max_sessions = 100;
        static constexpr size_t default_max_auth_attempts = 3;
        static constexpr size_t default_max_channels = 256;

        sihd::util::Result<void> set_port(int port);
        sihd::util::Result<void> set_bind_address(std::string_view addr);
        sihd::util::Result<void> set_rsa_key(std::string_view key_path);
        sihd::util::Result<void> set_ecdsa_key(std::string_view key_path);
        sihd::util::Result<void> set_authorized_keys_file(std::string_view path);
        // Pre-auth issue banner (MOTD) sent to clients before authentication
        sihd::util::Result<void> set_banner(std::string_view banner);
        sihd::util::Result<void> set_verbosity(int level);
        // a client still in its key exchange past these seconds is dropped
        sihd::util::Result<void> set_kex_timeout(int seconds);
        // a client not authenticated past it is dropped; 0 disables, a negative one is refused
        sihd::util::Result<void> set_auth_timeout(sihd::util::Duration timeout);
        // clients connected at once, authenticated or not: the next ones are closed at once; 0 means no limit
        void set_max_sessions(size_t count);
        // a client is dropped after this many refused attempts; 0 means no limit
        void set_max_auth_attempts(size_t count);
        // channels open at once in one session; 0 means no limit
        void set_max_channels(size_t count);

        void set_server_handler(ISshServerHandler *handler);
        ISshServerHandler *server_handler() const;

        int get_port() const;

        bool should_stop() const;

    protected:
        bool on_start() override;
        bool on_stop() override;

    private:
        void _check_not_running(std::string_view setting) const;

        struct Impl;
        std::unique_ptr<Impl> _impl_ptr;

        ISshServerHandler *_server_handler_ptr;
        std::atomic<bool> _stop;
};

} // namespace sihd::ssh

#endif
