#ifndef __SIHD_SSH_SSH_FUZZ_HELPER_HPP__
#define __SIHD_SSH_SSH_FUZZ_HELPER_HPP__

#include <chrono>
#include <fuzz_helper.hpp>
#include <string>
#include <thread>

#include <libssh/libssh.h>

#include <sihd/ssh/BasicSshServerHandler.hpp>
#include <sihd/ssh/SshKey.hpp>
#include <sihd/ssh/SshServer.hpp>
#include <sihd/ssh/SshSession.hpp>
#include <sihd/sys/fs.hpp>

namespace test
{

inline constexpr const char *fuzz_user = "fuzz";
inline constexpr const char *fuzz_password = "fuzz";

// a loopback server living as long as the process: a handshake per input is too slow
struct FuzzSshServer
{
        sihd::ssh::BasicSshServerHandler handler;
        sihd::ssh::SshServer server {"fuzz-ssh-server"};
        std::thread thread;

        void start(const std::string & directory)
        {
            const std::string host_key_path = sihd::sys::fs::combine(directory, "host_key");
            sihd::ssh::SshKey host_key;
            fuzz_check(host_key.generate(sihd::ssh::KeyType::EcdsaP256, 256).has_value(), "a host key is generated");
            fuzz_check(host_key.export_privkey_file(host_key_path).has_value(), "a host key is written");

            handler.add_allowed_user(fuzz_user, fuzz_password);
            fuzz_check(server.set_port(0).has_value(), "the server takes a port");
            fuzz_check(server.set_bind_address("127.0.0.1").has_value(), "the server takes an address");
            fuzz_check(server.set_ecdsa_key(host_key_path).has_value(), "the server takes its key");
            fuzz_check(server.set_auth_timeout(std::chrono::seconds(0)).has_value(), "the auth timeout is disabled");
            server.set_server_handler(&handler);

            thread = std::thread([this] { server.start(); });
            fuzz_check(server.wait_ready(std::chrono::seconds(10)), "the server starts");
        }

        void connect(sihd::ssh::SshSession & client, const std::string & ssh_dir)
        {
            fuzz_check(client.new_session().has_value(), "a client session is created");
            // without it a small packet waits for the delayed ack of the other side
            int no_delay = 1;
            fuzz_check(
                ssh_options_set(static_cast<ssh_session>(client.session()), SSH_OPTIONS_NODELAY, &no_delay) == SSH_OK,
                "the client sends without delay");
            fuzz_check(client.set_ssh_dir(ssh_dir).has_value(), "the client takes a private ssh directory");
            fuzz_check(client
                           .fast_connect({.user = fuzz_user,
                                          .host = "127.0.0.1",
                                          .port = server.get_port(),
                                          .process_config = false,
                                          .accept_unknown_host = true})
                           .has_value(),
                       "a client connects");
        }
};

} // namespace test

#endif
