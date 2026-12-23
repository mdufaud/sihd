#include <sihd/sys/platform.hpp>

#if !defined(__SIHD_WINDOWS__)
# include <arpa/inet.h>
# include <netinet/in.h>
#else
# include <winsock2.h>

# include <ws2tcpip.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include <libssh/callbacks.h>
#include <libssh/server.h>

#include <sihd/ssh/ISshServerHandler.hpp>
#include <sihd/ssh/SshChannel.hpp>
#include <sihd/ssh/SshKey.hpp>
#include <sihd/ssh/SshServer.hpp>
#include <sihd/ssh/SshSession.hpp>
#include <sihd/ssh/utils.hpp>
#include <sihd/sys/Poll.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/str.hpp>

#include "ssh_socket.hpp"

using namespace sihd::util;

namespace sihd::ssh
{

SIHD_LOGGER;

namespace
{

constexpr size_t channel_read_size = 32 * 1024;
// a listen socket that cannot accept (no descriptor left) stays readable: it is left alone meanwhile
constexpr auto accept_retry_delay = std::chrono::milliseconds(500);
// authorized_keys options this server already satisfies: any other one would be a restriction not applied
constexpr std::array<std::string_view, 4> satisfied_key_options = {
    "no-port-forwarding",
    "no-agent-forwarding",
    "no-x11-forwarding",
    "no-user-rc",
};

struct ChannelData
{
        // frees the libssh channel, unless detached
        std::unique_ptr<SshChannel> wrapper;
        bool has_pty;
        WinSize winsize;
        struct ssh_channel_callbacks_struct callbacks;
        // the handler refused data: what libssh holds is read once it accepts again
        bool has_unread_data = false;
        // window of the client at the last tick: another one means data went through
        uint32_t window = 0;
};

struct SessionData
{
        SshServer *server;
        SshSession *session;
        std::vector<std::unique_ptr<ChannelData>> channels;
        size_t auth_attempts;
        size_t max_auth_attempts;
        size_t max_channels;
        bool authenticated;
        std::chrono::steady_clock::time_point auth_deadline;
        // path of the file, read at each attempt like sshd: an edit applies to the next client
        std::string authorized_keys;

        // Callback structs must persist for the lifetime of the session
        struct ssh_server_callbacks_struct server_callbacks;

        bool has_spent_attempts() const { return max_auth_attempts > 0 && auth_attempts >= max_auth_attempts; }

        bool has_failed_auth(std::chrono::steady_clock::time_point now) const
        {
            return !authenticated && (this->has_spent_attempts() || now >= auth_deadline);
        }

        ChannelData *find_channel(ssh_channel raw_channel)
        {
            for (auto & ch : channels)
            {
                if (ch && ch->wrapper && ch->wrapper->channel() == raw_channel)
                    return ch.get();
            }
            return nullptr;
        }

        ChannelData *find_channel(SshChannel *wrapper)
        {
            for (auto & ch : channels)
            {
                if (ch && ch->wrapper.get() == wrapper)
                    return ch.get();
            }
            return nullptr;
        }
};

// libssh calls through C frames: an exception would terminate
template <auto Callback, auto Refused>
struct Guarded;

template <typename Return, typename... Args, Return (*Callback)(Args...), auto Refused>
struct Guarded<Callback, Refused>
{
        static Return call(Args... args) noexcept
        {
            try
            {
                return Callback(args...);
            }
            catch (const std::exception & exception)
            {
                SIHD_LOG(error, "SshServer: handler threw: {}", exception.what());
            }
            catch (...)
            {
                SIHD_LOG(error, "SshServer: handler threw an unknown exception");
            }
            return Refused;
        }
};

int callback_channel_pty_request(ssh_session, ssh_channel, const char *, int, int, int, int, void *);
int callback_channel_pty_resize(ssh_session, ssh_channel, int, int, int, int, void *);
int callback_channel_shell_request(ssh_session, ssh_channel, void *);
int callback_channel_exec_request(ssh_session, ssh_channel, const char *, void *);
int callback_channel_subsystem_request(ssh_session, ssh_channel, const char *, void *);
int callback_channel_data(ssh_session, ssh_channel, void *, uint32_t, int, void *);

int callback_auth_password(ssh_session session, const char *user, const char *password, void *userdata)
{
    (void)session;
    auto *data = static_cast<SessionData *>(userdata);
    if (data->server->server_handler() == nullptr)
    {
        SIHD_LOG(warning, "SshServer: no handler set, denying auth");
        return SSH_AUTH_DENIED;
    }

    if (data->has_spent_attempts())
        return SSH_AUTH_DENIED;
    data->auth_attempts++;

    bool allowed = data->server->server_handler()->on_auth_password(data->server,
                                                                    data->session,
                                                                    user ? user : "",
                                                                    password ? password : "");
    if (allowed)
    {
        data->authenticated = true;
        return SSH_AUTH_SUCCESS;
    }
    return SSH_AUTH_DENIED;
}

bool are_options_satisfied(std::span<const std::string> option_tokens)
{
    for (const std::string & token : option_tokens)
    {
        for (const std::string & option : str::split(token, ','))
        {
            if (!std::ranges::contains(satisfied_key_options, str::to_lower_copy(option)))
                return false;
        }
    }
    return true;
}

// a line is [options] keytype base64 [comment]: the first key type name starts the key
bool is_authorized_key(const std::string & authorized_keys_path, ssh_key pubkey)
{
    const auto lines = sihd::sys::fs::read_lines(authorized_keys_path);
    if (!lines)
        return false;
    for (const std::string & line : *lines)
    {
        const std::vector<std::string> tokens = str::split(line);
        if (tokens.empty() || tokens[0].starts_with('#'))
            continue;

        const auto type_it = std::ranges::find_if(tokens, [](const std::string & token) {
            return ssh_key_type_from_name(token.c_str()) != SSH_KEYTYPE_UNKNOWN;
        });
        if (type_it == tokens.end() || type_it + 1 == tokens.end())
            continue;
        if (!are_options_satisfied({tokens.begin(), type_it}))
        {
            SIHD_LOG(warning,
                     "SshServer: '{}' holds a key with an option not supported, key ignored",
                     authorized_keys_path);
            continue;
        }

        ssh_key listed = nullptr;
        if (ssh_pki_import_pubkey_base64((type_it + 1)->c_str(), ssh_key_type_from_name(type_it->c_str()), &listed)
            != SSH_OK)
            continue;

        const bool same = ssh_key_cmp(listed, pubkey, SSH_KEY_CMP_PUBLIC) == 0;
        ssh_key_free(listed);
        if (same)
            return true;
    }
    return false;
}

int callback_auth_pubkey(ssh_session session,
                         const char *user,
                         struct ssh_key_struct *pubkey,
                         char signature_state,
                         void *userdata)
{
    auto *data = static_cast<SessionData *>(userdata);
    (void)session;

    if (!data->authorized_keys.empty() && !is_authorized_key(data->authorized_keys, pubkey))
        return SSH_AUTH_DENIED;

    if (signature_state == SSH_PUBLICKEY_STATE_NONE)
        return SSH_AUTH_SUCCESS;

    if (signature_state != SSH_PUBLICKEY_STATE_VALID)
        return SSH_AUTH_DENIED;

    if (data->server->server_handler() == nullptr)
        return SSH_AUTH_DENIED;

    if (data->has_spent_attempts())
        return SSH_AUTH_DENIED;
    data->auth_attempts++;

    // Duplicate the key since libssh owns the original and will free it
    ssh_key key_dup = ssh_key_dup(pubkey);
    if (key_dup == nullptr)
        return SSH_AUTH_DENIED;

    SshKey key(key_dup);
    bool allowed = data->server->server_handler()->on_auth_pubkey(data->server, data->session, user ? user : "", key);
    if (allowed)
    {
        data->authenticated = true;
        return SSH_AUTH_SUCCESS;
    }
    return SSH_AUTH_DENIED;
}

bool is_closed(const ChannelData & channel)
{
    const auto raw_channel = static_cast<ssh_channel>(channel.wrapper->channel());
    return raw_channel == nullptr || ssh_channel_is_closed(raw_channel) != 0;
}

ssh_channel callback_channel_open(ssh_session session, void *userdata)
{
    auto *data = static_cast<SessionData *>(userdata);
    // a handler can hold a closed channel as long as it wants: only the open ones count
    const auto open_count = std::ranges::count_if(data->channels,
                                                  [](const auto & channel) { return !is_closed(*channel); });
    if (data->max_channels > 0 && static_cast<size_t>(open_count) >= data->max_channels)
    {
        SIHD_LOG(warning, "SshServer: channel refused, the session has {} open channels", open_count);
        return nullptr;
    }

    ssh_channel raw_channel = ssh_channel_new(session);
    if (raw_channel == nullptr)
        return nullptr;

    auto ch_data = std::make_unique<ChannelData>();
    ch_data->wrapper = std::make_unique<SshChannel>(raw_channel);
    ch_data->wrapper->set_userdata(data);
    ch_data->has_pty = false;
    ch_data->winsize = {};

    ssh_callbacks_init(&ch_data->callbacks);
    ch_data->callbacks.userdata = data;
    ch_data->callbacks.channel_pty_request_function = Guarded<callback_channel_pty_request, SSH_ERROR>::call;
    ch_data->callbacks.channel_pty_window_change_function = Guarded<callback_channel_pty_resize, SSH_ERROR>::call;
    ch_data->callbacks.channel_shell_request_function = Guarded<callback_channel_shell_request, SSH_ERROR>::call;
    ch_data->callbacks.channel_exec_request_function = Guarded<callback_channel_exec_request, SSH_ERROR>::call;
    ch_data->callbacks
        .channel_subsystem_request_function = Guarded<callback_channel_subsystem_request, SSH_ERROR>::call;
    ch_data->callbacks.channel_data_function = Guarded<callback_channel_data, 0>::call;

    ssh_set_channel_callbacks(raw_channel, &ch_data->callbacks);

    if (data->server->server_handler())
    {
        bool allowed = data->server->server_handler()->on_channel_open(data->server,
                                                                       data->session,
                                                                       ch_data->wrapper.get());
        if (!allowed)
            return nullptr;
    }

    data->channels.push_back(std::move(ch_data));

    SIHD_LOG(debug, "SshServer: channel opened (total: {})", data->channels.size());
    return raw_channel;
}

int callback_channel_pty_request(ssh_session session,
                                 ssh_channel channel,
                                 const char *term,
                                 int cols,
                                 int rows,
                                 int py,
                                 int px,
                                 void *userdata)
{
    auto *data = static_cast<SessionData *>(userdata);
    (void)session;

    WinSize ws;
    ws.ws_row = static_cast<uint16_t>(rows);
    ws.ws_col = static_cast<uint16_t>(cols);
    ws.ws_xpixel = static_cast<uint16_t>(px);
    ws.ws_ypixel = static_cast<uint16_t>(py);

    // RFC 4254: pty-req always targets an already-open channel.
    ChannelData *ch_data = data->find_channel(channel);
    if (!ch_data)
    {
        SIHD_LOG(warning, "SshServer: pty-req for unknown channel");
        return SSH_ERROR;
    }

    ch_data->has_pty = true;
    ch_data->winsize = ws;

    if (data->server->server_handler())
    {
        bool allowed = data->server->server_handler()->on_channel_request_pty(data->server,
                                                                              data->session,
                                                                              ch_data->wrapper.get(),
                                                                              term ? term : "",
                                                                              ws);
        return allowed ? SSH_OK : SSH_ERROR;
    }
    return SSH_OK;
}

int callback_channel_pty_resize(ssh_session session,
                                ssh_channel channel,
                                int cols,
                                int rows,
                                int py,
                                int px,
                                void *userdata)
{
    auto *data = static_cast<SessionData *>(userdata);
    (void)session;

    ChannelData *ch_data = data->find_channel(channel);
    if (!ch_data)
        return SSH_ERROR;

    ch_data->winsize.ws_row = static_cast<uint16_t>(rows);
    ch_data->winsize.ws_col = static_cast<uint16_t>(cols);
    ch_data->winsize.ws_xpixel = static_cast<uint16_t>(px);
    ch_data->winsize.ws_ypixel = static_cast<uint16_t>(py);

    if (data->server->server_handler())
    {
        data->server->server_handler()->on_channel_pty_resize(data->server,
                                                              data->session,
                                                              ch_data->wrapper.get(),
                                                              ch_data->winsize);
    }
    return SSH_OK;
}

int callback_channel_shell_request(ssh_session session, ssh_channel channel, void *userdata)
{
    auto *data = static_cast<SessionData *>(userdata);
    (void)session;

    ChannelData *ch_data = data->find_channel(channel);
    if (!ch_data)
        return SSH_ERROR;

    if (data->server->server_handler())
    {
        bool allowed = data->server->server_handler()->on_channel_request_shell(data->server,
                                                                                data->session,
                                                                                ch_data->wrapper.get());
        return allowed ? SSH_OK : SSH_ERROR;
    }
    return SSH_ERROR;
}

int callback_channel_exec_request(ssh_session session, ssh_channel channel, const char *command, void *userdata)
{
    auto *data = static_cast<SessionData *>(userdata);
    (void)session;

    ChannelData *ch_data = data->find_channel(channel);
    if (!ch_data)
        return SSH_ERROR;

    if (data->server->server_handler())
    {
        bool allowed = data->server->server_handler()->on_channel_request_exec(data->server,
                                                                               data->session,
                                                                               ch_data->wrapper.get(),
                                                                               command ? command : "");
        return allowed ? SSH_OK : SSH_ERROR;
    }
    return SSH_ERROR;
}

int callback_channel_subsystem_request([[maybe_unused]] ssh_session session,
                                       ssh_channel channel,
                                       const char *subsystem,
                                       void *userdata)
{
    auto *data = static_cast<SessionData *>(userdata);

    ChannelData *ch_data = data->find_channel(channel);
    if (!ch_data)
        return SSH_ERROR;

    if (data->server->server_handler())
    {
        bool allowed = data->server->server_handler()->on_channel_request_subsystem(data->server,
                                                                                    data->session,
                                                                                    ch_data->wrapper.get(),
                                                                                    subsystem ? subsystem : "");
        return allowed ? SSH_OK : SSH_ERROR;
    }
    return SSH_ERROR;
}

int callback_channel_data([[maybe_unused]] ssh_session session,
                          ssh_channel channel,
                          void *data_buf,
                          uint32_t len,
                          int is_stderr,
                          void *userdata)
{
    auto *data = static_cast<SessionData *>(userdata);

    ChannelData *ch_data = data->find_channel(channel);
    if (!ch_data)
        return len;

    ISshServerHandler *handler = data->server->server_handler();
    if (handler == nullptr)
        return len;
    if (ch_data->has_unread_data || !handler->accepts_channel_data(ch_data->wrapper.get()))
    {
        // only the main stream feeds a handler: what a client sends as stderr meanwhile is dropped
        ch_data->has_unread_data = ch_data->has_unread_data || is_stderr == 0;
        return is_stderr != 0 ? static_cast<int>(len) : 0;
    }
    handler->on_channel_data(data->server, data->session, ch_data->wrapper.get(), data_buf, len, is_stderr != 0);
    // a handler reading the channel itself (sftp) only saw the buffer: the bytes stay for its ssh_channel_read
    if (handler->channel_bypasses_data_callback(ch_data->wrapper.get()))
        return 0;
    return len;
}

// a session still in its key exchange, run across loop ticks so a stalled client cannot hold the loop
struct Handshake
{
        std::unique_ptr<SessionData> data;
        std::unique_ptr<SshSession> session;
        std::chrono::steady_clock::time_point deadline;
};

} // namespace

struct SshServer::Impl
{
        ssh_bind bind;
        ssh_event event;
        sihd::sys::Poll poll;
        std::vector<Handshake> handshakes;
        std::vector<std::unique_ptr<SshSession>> sessions;
        std::unordered_map<ssh_session, std::unique_ptr<SessionData>> session_data;

        int port;
        int actual_port;
        std::string bind_addr;
        std::string rsa_key;
        std::string ecdsa_key;
        std::string authorized_keys;
        std::string banner;
        int verbosity;
        int kex_timeout_sec;
        Duration auth_timeout = SshServer::default_auth_timeout;
        size_t max_sessions = SshServer::default_max_sessions;
        size_t max_auth_attempts = SshServer::default_max_auth_attempts;
        size_t max_channels = SshServer::default_max_channels;
        bool is_full = false;
        std::chrono::steady_clock::time_point next_accept;

        Impl():
            bind(nullptr),
            event(nullptr),
            port(22),
            actual_port(0),
            bind_addr("0.0.0.0"),
            verbosity(SSH_LOG_NOLOG),
            kex_timeout_sec(SshServer::default_kex_timeout_sec)
        {
        }

        ~Impl() { cleanup(); }

        void cleanup()
        {
            handshakes.clear();
            for (auto & [ssh_session_ptr, data] : session_data)
            {
                if (event)
                {
                    ssh_event_remove_session(event, ssh_session_ptr);
                }
                if (data)
                {
                    // Destroy subsystem handlers before their channel wrappers (mirrors cleanup_closed_sessions):
                    // otherwise handlers outliving the server handler dereference deleted SshChannel wrappers
                    if (data->server && data->session && data->server->server_handler())
                    {
                        data->server->server_handler()->on_session_closed(data->server, data->session);
                    }
                    for (auto & ch_data : data->channels)
                    {
                        if (ch_data && ch_data->wrapper)
                        {
                            ch_data->wrapper->detach();
                        }
                    }
                    data->channels.clear();
                }
            }

            session_data.clear();
            sessions.clear();

            if (event)
            {
                ssh_event_free(event);
                event = nullptr;
            }

            if (bind)
            {
                ssh_bind_free(bind);
                bind = nullptr;
            }
        }

        bool setup_bind(SshServer *server)
        {
            (void)server;
            bind = ssh_bind_new();
            if (bind == nullptr)
            {
                SIHD_LOG(error, "SshServer: failed to create ssh_bind");
                return false;
            }

            // Disable automatic loading of system configuration files
            // This prevents libssh from trying to load system keys like /etc/ssh/ssh_host_ecdsa_key
            int process_config = 0;
            ssh_bind_options_set(bind, SSH_BIND_OPTIONS_PROCESS_CONFIG, &process_config);

            ssh_bind_options_set(bind, SSH_BIND_OPTIONS_BINDADDR, bind_addr.c_str());
            ssh_bind_options_set(bind, SSH_BIND_OPTIONS_BINDPORT, &port);

            if (!rsa_key.empty())
                ssh_bind_options_set(bind, SSH_BIND_OPTIONS_HOSTKEY, rsa_key.c_str());
            if (!ecdsa_key.empty())
                ssh_bind_options_set(bind, SSH_BIND_OPTIONS_HOSTKEY, ecdsa_key.c_str());

            if (verbosity > 0)
            {
                ssh_bind_options_set(bind, SSH_BIND_OPTIONS_LOG_VERBOSITY, &verbosity);
            }

            if (ssh_bind_listen(bind) < 0)
            {
                SIHD_LOG(error, "SshServer: failed to listen: {}", ssh_get_error(bind));
                return false;
            }

            if (port == 0)
            {
                socket_t fd = ssh_bind_get_fd(bind);
                if (fd != SSH_INVALID_SOCKET)
                {
                    struct sockaddr_in addr;
                    socklen_t addr_len = sizeof(addr);
                    if (getsockname(fd, (struct sockaddr *)&addr, &addr_len) == 0)
                    {
                        actual_port = ntohs(addr.sin_port);
                    }
                    else
                    {
                        SIHD_LOG(warning, "SshServer: failed to get actual port");
                        actual_port = port;
                    }
                }
            }
            else
            {
                actual_port = port;
            }

            ssh_bind_set_blocking(bind, 0);
            set_socket_not_inherited(ssh_bind_get_fd(bind));

            SIHD_LOG(info, "SshServer: listening on {}:{}", bind_addr, actual_port);
            return true;
        }

        bool accept_session(SshServer *server)
        {
            ssh_session session = ssh_new();
            if (session == nullptr)
            {
                SIHD_LOG(error, "SshServer: failed to create session");
                return false;
            }

            int rc = ssh_bind_accept(bind, session);
            if (rc == SSH_AGAIN)
            {
                // No connection waiting, normal for non-blocking
                ssh_free(session);
                return false;
            }

            if (rc == SSH_ERROR)
            {
                SIHD_LOG(error, "SshServer: accept failed: {}", ssh_get_error(bind));
                ssh_free(session);
                next_accept = std::chrono::steady_clock::now() + accept_retry_delay;
                return false;
            }
            set_socket_not_inherited(ssh_get_fd(session));

            const bool was_full = std::exchange(
                is_full,
                max_sessions > 0 && sessions.size() + handshakes.size() >= max_sessions);
            if (is_full)
            {
                if (!was_full)
                    SIHD_LOG(warning, "SshServer: {} sessions open, new connections are refused", max_sessions);
                ssh_free(session);
                return false;
            }

            SIHD_LOG(info, "SshServer: accepted new connection");

            auto session_wrapper = std::make_unique<SshSession>(session);
            session_wrapper->set_blocking(false);

            auto data = std::make_unique<SessionData>(SessionData {.server = server,
                                                                   .session = session_wrapper.get(),
                                                                   .channels = {},
                                                                   .auth_attempts = 0,
                                                                   .max_auth_attempts = max_auth_attempts,
                                                                   .max_channels = max_channels,
                                                                   .authenticated = false,
                                                                   .auth_deadline = {},
                                                                   .authorized_keys = authorized_keys,
                                                                   .server_callbacks = {}});
            session_wrapper->set_userdata(data.get());

            ssh_callbacks_init(&data->server_callbacks);
            data->server_callbacks.userdata = data.get();
            data->server_callbacks.auth_password_function = Guarded<callback_auth_password, SSH_AUTH_DENIED>::call;
            data->server_callbacks.auth_pubkey_function = Guarded<callback_auth_pubkey, SSH_AUTH_DENIED>::call;
            data->server_callbacks
                .channel_open_request_session_function = Guarded<callback_channel_open, nullptr>::call;

            const ISshServerHandler *handler = server->server_handler();
            if (!authorized_keys.empty() || (handler != nullptr && handler->announces_pubkey_auth()))
                ssh_set_auth_methods(session, SSH_AUTH_METHOD_PASSWORD | SSH_AUTH_METHOD_PUBLICKEY);
            else
                ssh_set_auth_methods(session, SSH_AUTH_METHOD_PASSWORD);

            ssh_set_server_callbacks(session, &data->server_callbacks);

            handshakes.push_back(
                {.data = std::move(data),
                 .session = std::move(session_wrapper),
                 .deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kex_timeout_sec)});
            return true;
        }

        void continue_key_exchanges(SshServer *server)
        {
            const auto now = std::chrono::steady_clock::now();
            for (auto it = handshakes.begin(); it != handshakes.end();)
            {
                ssh_session session = static_cast<ssh_session>(it->session->session());
                const int rc = ssh_handle_key_exchange(session);
                if (rc == SSH_AGAIN && now < it->deadline)
                {
                    ++it;
                    continue;
                }
                if (rc == SSH_OK)
                    this->open_session(server, std::move(*it));
                else if (rc == SSH_AGAIN)
                    SIHD_LOG(error, "SshServer: key exchange timed out");
                else
                    SIHD_LOG(error, "SshServer: key exchange failed: {}", ssh_get_error(session));
                it = handshakes.erase(it);
            }
        }

        void open_session(SshServer *server, Handshake handshake)
        {
            ssh_session session = static_cast<ssh_session>(handshake.session->session());
            SIHD_LOG(debug, "SshServer: key exchange completed");

            // Send the pre-auth issue banner (MOTD) before auth
            if (!banner.empty())
            {
                ssh_string banner_str = ssh_string_from_char(banner.c_str());
                if (banner_str != nullptr)
                {
                    ssh_send_issue_banner(session, banner_str);
                    ssh_string_free(banner_str);
                }
            }

            handshake.data->auth_deadline = auth_timeout > 0 ? std::chrono::steady_clock::now()
                                                                   + std::chrono::nanoseconds(auth_timeout)
                                                             : std::chrono::steady_clock::time_point::max();
            session_data[session] = std::move(handshake.data);
            ssh_event_add_session(event, session);

            SIHD_LOG(debug, "SshServer: session added to event loop");

            if (server->server_handler())
            {
                server->server_handler()->on_session_opened(server, handshake.session.get());
            }

            sessions.push_back(std::move(handshake.session));
        }

        void cleanup_session(ssh_session session)
        {
            auto it = session_data.find(session);
            if (it != session_data.end())
            {
                if (it->second)
                {
                    for (auto & ch_data : it->second->channels)
                    {
                        if (ch_data && ch_data->wrapper)
                        {
                            // Detach first - libssh already freed the channel when session closed
                            ch_data->wrapper->detach();
                        }
                    }
                    it->second->channels.clear();
                }
                session_data.erase(it);
            }

            ssh_event_remove_session(event, session);

            sessions.erase(
                std::remove_if(sessions.begin(),
                               sessions.end(),
                               [session](const std::unique_ptr<SshSession> & s) { return s->session() == session; }),
                sessions.end());
        }

        void cleanup_closed_sessions(SshServer *server)
        {
            std::vector<ssh_session> to_remove;
            const auto now = std::chrono::steady_clock::now();

            for (auto & session_wrapper : sessions)
            {
                ssh_session session = static_cast<ssh_session>(session_wrapper->session());

                int status = ssh_get_status(session);
                const bool has_failed_auth = session_data[session]->has_failed_auth(now);
                if (has_failed_auth)
                    SIHD_LOG(info, "SshServer: session dropped without authentication");
                if (has_failed_auth || (status & (SSH_CLOSED | SSH_CLOSED_ERROR)) != 0)
                {
                    SIHD_LOG(debug, "SshServer: session closed, status={}", status);
                    to_remove.push_back(session);

                    if (server->server_handler())
                    {
                        server->server_handler()->on_session_closed(server, session_wrapper.get());
                    }
                }
            }

            for (auto session : to_remove)
            {
                this->cleanup_session(session);
            }
        }

        void read_refused_data(SshServer *server, SessionData & data, ChannelData & channel)
        {
            ISshServerHandler *handler = server->server_handler();
            std::array<char, channel_read_size> buffer;
            while (channel.has_unread_data && handler->accepts_channel_data(channel.wrapper.get()))
            {
                const int size = ssh_channel_read_nonblocking(static_cast<ssh_channel>(channel.wrapper->channel()),
                                                              buffer.data(),
                                                              buffer.size(),
                                                              0);
                if (size <= 0)
                    channel.has_unread_data = false;
                else
                    handler->on_channel_data(server, data.session, channel.wrapper.get(), buffer.data(), size, false);
            }
        }

        // true when data went through a channel since the last call
        bool update_channels(SshServer *server)
        {
            bool is_active = false;
            if (server->server_handler() == nullptr)
                return is_active;
            for (auto & [session, data] : session_data)
            {
                // the reads run the callbacks of libssh, which can open a channel
                for (size_t i = 0; i < data->channels.size(); ++i)
                {
                    ChannelData & channel = *data->channels[i];
                    this->read_refused_data(server, *data, channel);
                    const auto raw_channel = static_cast<ssh_channel>(channel.wrapper->channel());
                    const uint32_t window = raw_channel != nullptr ? ssh_channel_window_size(raw_channel) : 0;
                    is_active = is_active || window != channel.window;
                    channel.window = window;
                }

                // the free of a channel sends its close and can run the callbacks: out of the list first
                std::vector<std::unique_ptr<ChannelData>> closed;
                for (size_t i = data->channels.size(); i > 0; --i)
                {
                    std::unique_ptr<ChannelData> & channel = data->channels[i - 1];
                    if (is_closed(*channel)
                        && server->server_handler()->on_channel_closed(server, data->session, channel->wrapper.get()))
                    {
                        closed.push_back(std::move(channel));
                        data->channels.erase(data->channels.begin() + static_cast<ptrdiff_t>(i - 1));
                    }
                }
            }
            return is_active;
        }

        void watch_session(const SshSession & session_wrapper)
        {
            int sfd = static_cast<int>(ssh_get_fd(static_cast<ssh_session>(session_wrapper.session())));
            if (sfd >= 0)
                poll.set_read_fd(sfd);
        }

        bool run_event_loop(SshServer *server)
        {
            event = ssh_event_new();
            if (event == nullptr)
            {
                SIHD_LOG(error, "SshServer: failed to create event");
                return false;
            }

            int bind_fd = ssh_bind_get_fd(bind);
            if (bind_fd < 0)
            {
                SIHD_LOG(error, "SshServer: failed to get bind fd");
                return false;
            }

            server->service_set_ready();

            // ssh_event_dopoll() blocks indefinitely once a session is registered (it honours the session's
            // own timeout, not the argument): poll bind + session fds, then dopoll(event, 0), 100ms cap
            constexpr int max_wait_timeout_ms = 100;
            int wait_timeout_ms = max_wait_timeout_ms;
            poll.set_limit(-1);
            while (!server->should_stop())
            {
                poll.clear_fds();
                if (std::chrono::steady_clock::now() >= next_accept)
                    poll.set_read_fd(bind_fd);
                for (auto & session_wrapper : sessions)
                    this->watch_session(*session_wrapper);
                for (auto & handshake : handshakes)
                    this->watch_session(*handshake.session);

                poll.poll(wait_timeout_ms);

                bool bind_readable = false;
                for (const auto & ev : poll.events())
                {
                    if (ev.fd == bind_fd && ev.readable)
                    {
                        bind_readable = true;
                        break;
                    }
                }
                if (bind_readable)
                    this->accept_session(server);
                this->continue_key_exchanges(server);

                // an event without session fails its dopoll
                if (!sessions.empty() && ssh_event_dopoll(event, 0) == SSH_ERROR)
                    SIHD_LOG(error, "SshServer: session dispatch failed");

                if (server->server_handler())
                {
                    server->server_handler()->on_poll(server);
                }
                // nothing polls the output of a process: the next one is looked for soon, then less and less often
                wait_timeout_ms = this->update_channels(server) ? 1
                                                                : std::min(wait_timeout_ms * 2, max_wait_timeout_ms);

                this->cleanup_closed_sessions(server);
            }

            return true;
        }
};

SIHD_REGISTER_FACTORY(SshServer)

SshServer::SshServer(const std::string & name, Node *parent):
    Named(name, parent),
    Configurable(),
    _server_handler_ptr(nullptr),
    _stop(false)
{
    _impl_ptr = std::make_unique<Impl>();
    SIHD_UNEXPECTED_LOG(utils::init());
}

SshServer::~SshServer()
{
    if (this->is_running())
        this->stop();
    SIHD_UNEXPECTED_LOG(utils::finalize());
}

Result<void> SshServer::set_port(int port)
{
    if (this->is_running())
        return std::unexpected(Error(ErrorCode::not_initialized, "cannot change port while running"));
    _impl_ptr->port = port;
    return {};
}

Result<void> SshServer::set_bind_address(std::string_view addr)
{
    if (this->is_running())
        return std::unexpected(Error(ErrorCode::not_initialized, "cannot change bind address while running"));
    _impl_ptr->bind_addr = addr;
    return {};
}

Result<void> SshServer::set_rsa_key(std::string_view key_path)
{
    if (this->is_running())
        return std::unexpected(Error(ErrorCode::not_initialized, "cannot change keys while running"));
    _impl_ptr->rsa_key = key_path;
    return {};
}

Result<void> SshServer::set_ecdsa_key(std::string_view key_path)
{
    if (this->is_running())
        return std::unexpected(Error(ErrorCode::not_initialized, "cannot change keys while running"));
    _impl_ptr->ecdsa_key = key_path;
    return {};
}

Result<void> SshServer::set_authorized_keys_file(std::string_view path)
{
    if (this->is_running())
        return std::unexpected(Error(ErrorCode::not_initialized, "cannot change authorized_keys while running"));
    _impl_ptr->authorized_keys = path;
    return {};
}

Result<void> SshServer::set_banner(std::string_view banner)
{
    if (this->is_running())
        return std::unexpected(Error(ErrorCode::not_initialized, "cannot change banner while running"));
    _impl_ptr->banner = banner;
    return {};
}

Result<void> SshServer::set_verbosity(int level)
{
    _impl_ptr->verbosity = level;
    return {};
}

Result<void> SshServer::set_kex_timeout(int seconds)
{
    if (this->is_running())
        return std::unexpected(Error(ErrorCode::not_initialized, "cannot change kex timeout while running"));
    _impl_ptr->kex_timeout_sec = seconds;
    return {};
}

Result<void> SshServer::set_auth_timeout(Duration timeout)
{
    this->_check_not_running("auth timeout");
    if (timeout < 0)
        return std::unexpected(Error(ErrorCode::invalid_argument, "the auth timeout cannot be negative"));
    _impl_ptr->auth_timeout = timeout;
    return {};
}

void SshServer::set_max_sessions(size_t count)
{
    this->_check_not_running("max sessions");
    _impl_ptr->max_sessions = count;
}

void SshServer::set_max_auth_attempts(size_t count)
{
    this->_check_not_running("max auth attempts");
    _impl_ptr->max_auth_attempts = count;
}

void SshServer::set_max_channels(size_t count)
{
    this->_check_not_running("max channels");
    _impl_ptr->max_channels = count;
}

void SshServer::_check_not_running(std::string_view setting) const
{
    if (this->is_running())
        throw std::logic_error(fmt::format("SshServer: cannot change {} while running", setting));
}

void SshServer::set_server_handler(ISshServerHandler *handler)
{
    _server_handler_ptr = handler;
}

int SshServer::get_port() const
{
    return _impl_ptr->actual_port != 0 ? _impl_ptr->actual_port : _impl_ptr->port;
}

bool SshServer::on_start()
{
    // clears a request_stop of the last run: a stop() is read from the controller flag, never erased here
    _stop = false;

    Defer defer_finalize([this] { _impl_ptr->cleanup(); });

    return _impl_ptr->setup_bind(this) && _impl_ptr->run_event_loop(this);
}

bool SshServer::on_stop()
{
    _stop = true;
    return true;
}

ISshServerHandler *SshServer::server_handler() const
{
    return _server_handler_ptr;
}

bool SshServer::should_stop() const
{
    return _stop.load() || this->service_stop_requested();
}

} // namespace sihd::ssh
