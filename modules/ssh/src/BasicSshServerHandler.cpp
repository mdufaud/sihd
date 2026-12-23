#include <sihd/ssh/BasicSshServerHandler.hpp>
#include <sihd/ssh/SshChannel.hpp>
#include <sihd/ssh/SshKey.hpp>
#include <sihd/ssh/SshServer.hpp>
#include <sihd/ssh/SshSession.hpp>
#include <sihd/ssh/SshSubsystemExec.hpp>
#include <sihd/ssh/utils.hpp>
#include <sihd/util/ArrayView.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/str.hpp>

using namespace sihd::util;

namespace sihd::ssh
{

SIHD_LOGGER;

namespace
{

// the server poll only wakes on client traffic: output left for the next tick waits its timeout
constexpr int max_forwards_per_poll = 256;

// its duration depends on the given text only: the reply tells nothing of the expected one
bool is_same_secret(std::string_view expected, std::string_view given)
{
    volatile unsigned char difference = expected.size() == given.size() ? 0 : 1;
    for (size_t i = 0; i < given.size(); ++i)
    {
        const char expected_char = expected.empty() ? '\0' : expected[i % expected.size()];
        difference = difference | static_cast<unsigned char>(expected_char ^ given[i]);
    }
    return difference == 0;
}

} // namespace

BasicSshServerHandler::BasicSshServerHandler(): _default_exec_fork_mode(false), _next_session_id(1)
{
    SIHD_UNEXPECTED_LOG(utils::init());
}

BasicSshServerHandler::~BasicSshServerHandler()
{
    _sessions.clear();
    SIHD_UNEXPECTED_LOG(utils::finalize());
}

void BasicSshServerHandler::add_allowed_user(const std::string & user, const std::string & password)
{
    _allowed_users[user] = password;
}

void BasicSshServerHandler::remove_allowed_user(const std::string & user)
{
    _allowed_users.erase(user);
}

void BasicSshServerHandler::clear_allowed_users()
{
    _allowed_users.clear();
}

void BasicSshServerHandler::add_allowed_pubkey(const std::string & user, const std::string & pubkey_base64)
{
    _allowed_pubkeys[user].emplace_back(pubkey_base64);
}

void BasicSshServerHandler::set_auth_password_callback(AuthPasswordCallback callback)
{
    _auth_password_callback = std::move(callback);
}

void BasicSshServerHandler::set_auth_pubkey_callback(AuthPubkeyCallback callback)
{
    _auth_pubkey_callback = std::move(callback);
}

void BasicSshServerHandler::set_shell_handler_callback(ShellHandlerCallback callback)
{
    _shell_callback = std::move(callback);
}

void BasicSshServerHandler::set_exec_handler_callback(ExecHandlerCallback callback)
{
    _exec_callback = std::move(callback);
}

void BasicSshServerHandler::set_subsystem_handler_callback(SubsystemHandlerCallback callback)
{
    _subsystem_callback = std::move(callback);
}

void BasicSshServerHandler::set_default_exec_fork_mode(bool enable)
{
    _default_exec_fork_mode = enable;
}

void BasicSshServerHandler::set_default_shell(std::string_view shell)
{
    _default_shell = shell;
}

uint64_t BasicSshServerHandler::session_id(SshSession *session) const
{
    std::lock_guard<std::mutex> lock(_sessions_mtx);
    auto it = _sessions.find(session);
    if (it != _sessions.end())
    {
        return it->second.id;
    }
    return 0;
}

size_t BasicSshServerHandler::session_count() const
{
    std::lock_guard<std::mutex> lock(_sessions_mtx);
    return _sessions.size();
}

size_t BasicSshServerHandler::channel_count(SshSession *session) const
{
    std::lock_guard<std::mutex> lock(_sessions_mtx);
    auto it = _sessions.find(session);
    if (it != _sessions.end())
    {
        return it->second.channels.size();
    }
    return 0;
}

BasicSshServerHandler::EventCounters BasicSshServerHandler::counters() const
{
    std::lock_guard<std::mutex> lock(_counters_mtx);
    return _counters;
}

void BasicSshServerHandler::reset_counters()
{
    std::lock_guard<std::mutex> lock(_counters_mtx);
    _counters = {};
}

void BasicSshServerHandler::inc_counter(size_t EventCounters::*field)
{
    std::lock_guard<std::mutex> lock(_counters_mtx);
    ++(_counters.*field);
}

bool BasicSshServerHandler::on_auth_password([[maybe_unused]] SshServer *server,
                                             SshSession *session,
                                             std::string_view user,
                                             std::string_view password)
{
    auto it = _allowed_users.find(std::string(user));
    const bool is_known = it != _allowed_users.end();
    const bool is_same = is_same_secret(is_known ? std::string_view(it->second) : "", password);
    if (is_known && is_same)
    {
        SIHD_LOG(debug, "BasicSshServerHandler: password auth success for user '{}'", str::escape_control(user));
        inc_counter(&EventCounters::auth_password_success);
        return true;
    }

    if (_auth_password_callback && _auth_password_callback(session, user, password))
    {
        SIHD_LOG(debug,
                 "BasicSshServerHandler: password auth (callback) success for user '{}'",
                 str::escape_control(user));
        inc_counter(&EventCounters::auth_password_success);
        return true;
    }

    SIHD_LOG(debug, "BasicSshServerHandler: password auth failed for user '{}'", str::escape_control(user));
    inc_counter(&EventCounters::auth_password_fail);
    return false;
}

bool BasicSshServerHandler::on_auth_pubkey([[maybe_unused]] SshServer *server,
                                           SshSession *session,
                                           std::string_view user,
                                           const SshKey & key)
{
    auto it = _allowed_pubkeys.find(std::string(user));
    if (it != _allowed_pubkeys.end())
    {
        std::string key_base64 = key.base64();
        for (const auto & allowed_key : it->second)
        {
            if (allowed_key == key_base64)
            {
                SIHD_LOG(debug, "BasicSshServerHandler: pubkey auth success for user '{}'", str::escape_control(user));
                inc_counter(&EventCounters::auth_pubkey_success);
                return true;
            }
        }
    }

    if (_auth_pubkey_callback && _auth_pubkey_callback(session, user, key))
    {
        SIHD_LOG(debug,
                 "BasicSshServerHandler: pubkey auth (callback) success for user '{}'",
                 str::escape_control(user));
        inc_counter(&EventCounters::auth_pubkey_success);
        return true;
    }

    SIHD_LOG(debug, "BasicSshServerHandler: pubkey auth failed for user '{}'", str::escape_control(user));
    inc_counter(&EventCounters::auth_pubkey_fail);
    return false;
}

void BasicSshServerHandler::on_session_opened([[maybe_unused]] SshServer *server, SshSession *session)
{
    uint64_t id;
    {
        std::lock_guard<std::mutex> lock(_sessions_mtx);
        SessionState state;
        state.id = _next_session_id++;
        id = state.id;
        _sessions[session] = std::move(state);
    }

    inc_counter(&EventCounters::sessions_opened);
    SIHD_LOG(debug, "BasicSshServerHandler: session {} opened", id);
}

void BasicSshServerHandler::on_session_closed([[maybe_unused]] SshServer *server, SshSession *session)
{
    {
        std::lock_guard<std::mutex> lock(_sessions_mtx);
        auto it = _sessions.find(session);
        if (it != _sessions.end())
        {
            SIHD_LOG(debug,
                     "BasicSshServerHandler: session {} closed ({} channels)",
                     it->second.id,
                     it->second.channels.size());
            for (const auto & [channel, ch_state] : it->second.channels)
            {
                _channel_index.erase(channel);
            }
            _sessions.erase(it);
        }
    }
    inc_counter(&EventCounters::sessions_closed);
}

bool BasicSshServerHandler::on_channel_open([[maybe_unused]] SshServer *server,
                                            SshSession *session,
                                            SshChannel *channel)
{
    uint64_t id;
    size_t channel_total;
    {
        std::lock_guard<std::mutex> lock(_sessions_mtx);
        auto it = _sessions.find(session);
        if (it == _sessions.end())
        {
            SIHD_LOG(error, "BasicSshServerHandler: channel open for unknown session");
            return false;
        }

        ChannelState ch_state;
        ch_state.has_pty = false;
        ch_state.winsize = {};
        auto [ch_it, inserted] = it->second.channels.insert_or_assign(channel, std::move(ch_state));
        _channel_index[channel] = &ch_it->second;
        id = it->second.id;
        channel_total = it->second.channels.size();
    }

    inc_counter(&EventCounters::channels_opened);
    SIHD_LOG(debug, "BasicSshServerHandler: channel opened for session {} (total: {})", id, channel_total);
    return true;
}

bool BasicSshServerHandler::on_channel_request_pty([[maybe_unused]] SshServer *server,
                                                   SshSession *session,
                                                   SshChannel *channel,
                                                   [[maybe_unused]] std::string_view term,
                                                   const WinSize & size)
{
    ChannelState *state = get_channel_state(session, channel);
    if (!state)
    {
        return false;
    }

    state->has_pty = true;
    state->winsize = size;

    SIHD_LOG(debug, "BasicSshServerHandler: PTY requested ({}x{})", size.ws_col, size.ws_row);
    return true;
}

bool BasicSshServerHandler::on_channel_request_shell([[maybe_unused]] SshServer *server,
                                                     SshSession *session,
                                                     SshChannel *channel)
{
    ChannelState *state = get_channel_state(session, channel);
    if (!state)
    {
        return false;
    }

    ISshSubsystemHandler *handler = nullptr;

    if (_shell_callback)
    {
        handler = _shell_callback(session, channel, state->has_pty, state->winsize);
    }

    if (!handler)
    {
        SIHD_LOG(warning, "BasicSshServerHandler: shell request rejected");
        return false;
    }

    state->handler.reset(handler);
    if (!state->handler->on_start(channel, state->has_pty, state->winsize))
    {
        SIHD_LOG(error, "BasicSshServerHandler: shell handler failed to start");
        state->handler.reset();
        return false;
    }

    inc_counter(&EventCounters::shell_requests);
    SIHD_LOG(debug, "BasicSshServerHandler: shell session started");
    return true;
}

bool BasicSshServerHandler::on_channel_request_exec([[maybe_unused]] SshServer *server,
                                                    SshSession *session,
                                                    SshChannel *channel,
                                                    std::string_view command)
{
    ChannelState *state = get_channel_state(session, channel);
    if (!state)
    {
        return false;
    }

    ISshSubsystemHandler *handler = nullptr;

    if (_exec_callback)
    {
        handler = _exec_callback(session, channel, command, state->has_pty, state->winsize);
    }

    if (!handler)
    {
        SIHD_LOG(warning, "BasicSshServerHandler: exec request rejected for command: {}", str::escape_control(command));
        return false;
    }

    state->handler.reset(handler);
    if (!state->handler->on_start(channel, state->has_pty, state->winsize))
    {
        SIHD_LOG(error, "BasicSshServerHandler: exec handler failed to start");
        state->handler.reset();
        return false;
    }

    inc_counter(&EventCounters::exec_requests);
    SIHD_LOG(debug, "BasicSshServerHandler: exec started: {}", str::escape_control(command));
    return true;
}

bool BasicSshServerHandler::on_channel_request_subsystem([[maybe_unused]] SshServer *server,
                                                         SshSession *session,
                                                         SshChannel *channel,
                                                         std::string_view subsystem)
{
    ChannelState *state = get_channel_state(session, channel);
    if (!state)
    {
        return false;
    }

    ISshSubsystemHandler *handler = nullptr;

    if (_subsystem_callback)
    {
        handler = _subsystem_callback(session, channel, subsystem, state->has_pty, state->winsize);
    }

    if (!handler)
    {
        SIHD_LOG(warning, "BasicSshServerHandler: subsystem '{}' not supported", str::escape_control(subsystem));
        return false;
    }

    state->handler.reset(handler);

    if (!state->handler->on_start(channel, state->has_pty, state->winsize))
    {
        SIHD_LOG(error,
                 "BasicSshServerHandler: subsystem '{}' handler failed to start",
                 str::escape_control(subsystem));
        state->handler.reset();
        return false;
    }

    inc_counter(&EventCounters::subsystem_requests);
    SIHD_LOG(debug, "BasicSshServerHandler: subsystem '{}' started", str::escape_control(subsystem));
    return true;
}

void BasicSshServerHandler::on_channel_data([[maybe_unused]] SshServer *server,
                                            SshSession *session,
                                            SshChannel *channel,
                                            const void *data,
                                            size_t len,
                                            [[maybe_unused]] bool is_stderr)
{
    ChannelState *state = get_channel_state(session, channel);
    if (!state || !state->handler)
    {
        return;
    }

    // a handler reading the channel itself is shown the same buffered bytes again until it reads them
    if (!state->handler->manages_channel_io())
    {
        std::lock_guard<std::mutex> lock(_counters_mtx);
        ++_counters.data_received;
        _counters.bytes_received += len;
    }
    state->handler->on_data(data, len);
}

void BasicSshServerHandler::on_channel_pty_resize([[maybe_unused]] SshServer *server,
                                                  SshSession *session,
                                                  SshChannel *channel,
                                                  const WinSize & size)
{
    ChannelState *state = get_channel_state(session, channel);
    if (!state)
    {
        return;
    }

    state->winsize = size;

    if (state->handler)
    {
        state->handler->on_resize(size);
    }
}

ISshSubsystemHandler *BasicSshServerHandler::get_channel_handler(SshChannel *channel) const
{
    std::lock_guard<std::mutex> lock(_sessions_mtx);
    auto it = _channel_index.find(channel);
    return it != _channel_index.end() ? it->second->handler.get() : nullptr;
}

bool BasicSshServerHandler::announces_pubkey_auth() const
{
    return !_allowed_pubkeys.empty() || _auth_pubkey_callback != nullptr;
}

bool BasicSshServerHandler::accepts_channel_data(SshChannel *channel) const
{
    const ISshSubsystemHandler *handler = this->get_channel_handler(channel);
    return handler == nullptr || handler->accepts_data();
}

bool BasicSshServerHandler::on_channel_closed([[maybe_unused]] SshServer *server,
                                              SshSession *session,
                                              SshChannel *channel)
{
    std::lock_guard<std::mutex> lock(_sessions_mtx);
    auto it = _channel_index.find(channel);
    if (it == _channel_index.end())
        return true;
    // on_poll closes the handler once its command is done
    if (it->second->handler)
        return false;
    _channel_index.erase(it);
    if (auto session_it = _sessions.find(session); session_it != _sessions.end())
        session_it->second.channels.erase(channel);
    return true;
}

bool BasicSshServerHandler::channel_bypasses_data_callback(SshChannel *channel) const
{
    const ISshSubsystemHandler *handler = this->get_channel_handler(channel);
    return handler != nullptr && handler->manages_channel_io();
}

void BasicSshServerHandler::on_poll([[maybe_unused]] SshServer *server)
{
    // a write on a channel can run the callbacks of libssh, which open channels: the maps are not walked
    std::vector<std::pair<SshSession *, SshChannel *>> channels;
    {
        std::lock_guard<std::mutex> lock(_sessions_mtx);
        for (const auto & [session, session_state] : _sessions)
        {
            for (const auto & [channel, ch_state] : session_state.channels)
            {
                if (ch_state.handler)
                    channels.emplace_back(session, channel);
            }
        }
    }

    for (const auto & [session, channel] : channels)
    {
        ChannelState *state = get_channel_state(session, channel);
        if (state == nullptr || !state->handler)
            continue;
        if (state->handler->is_running())
        {
            poll_handler(channel, *state);
            continue;
        }

        const int exit_code = state->handler->on_close();

        // Handlers managing their own I/O (like SFTP) get the channel closed internally (via sftp_free);
        // other handlers close the channel themselves
        if (!state->handler->manages_channel_io())
        {
            if (exit_code >= 0)
            {
                SIHD_UNEXPECTED_LOG(channel->request_send_exit_status(exit_code));
            }

            SIHD_UNEXPECTED_LOG(channel->send_eof());
            SIHD_UNEXPECTED_LOG(channel->close());
        }

        std::lock_guard<std::mutex> lock(_sessions_mtx);
        _channel_index.erase(channel);
        if (auto session_it = _sessions.find(session); session_it != _sessions.end())
            session_it->second.channels.erase(channel);
    }
}

BasicSshServerHandler::ChannelState *BasicSshServerHandler::get_channel_state(SshSession *session, SshChannel *channel)
{
    std::lock_guard<std::mutex> lock(_sessions_mtx);
    auto session_it = _sessions.find(session);
    if (session_it == _sessions.end())
    {
        return nullptr;
    }

    auto channel_it = session_it->second.channels.find(channel);
    if (channel_it == session_it->second.channels.end())
    {
        return nullptr;
    }

    return &channel_it->second;
}

void BasicSshServerHandler::poll_handler(SshChannel *channel, ChannelState & state)
{
    int forwards = 0;
    while (forwards < max_forwards_per_poll && state.handler->forward_output())
        ++forwards;
    // the channel stays at end of file: the handler hears it once
    if (channel->is_eof() && !state.eof_notified)
    {
        state.eof_notified = true;
        state.handler->on_eof();
    }
}

} // namespace sihd::ssh
