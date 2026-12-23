#include <sihd/ssh/ISshServerHandler.hpp>

namespace sihd::ssh
{

void ISshServerHandler::on_poll([[maybe_unused]] SshServer *server) {}

bool ISshServerHandler::announces_pubkey_auth() const
{
    return false;
}

bool ISshServerHandler::accepts_channel_data([[maybe_unused]] SshChannel *channel) const
{
    return true;
}

bool ISshServerHandler::on_channel_closed([[maybe_unused]] SshServer *server,
                                          [[maybe_unused]] SshSession *session,
                                          [[maybe_unused]] SshChannel *channel)
{
    return false;
}

bool ISshServerHandler::channel_bypasses_data_callback([[maybe_unused]] SshChannel *channel) const
{
    return false;
}

} // namespace sihd::ssh
