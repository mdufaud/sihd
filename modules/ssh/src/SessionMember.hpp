#ifndef __SIHD_SSH_SRC_SESSIONMEMBER_HPP__
#define __SIHD_SSH_SRC_SESSIONMEMBER_HPP__

#include <functional>

#include <libssh/libssh.h>

namespace sihd::ssh
{

enum class SessionEnd
{
    // libssh frees the channels, the session can connect again
    disconnected,
    freed,
};

// an object made from a libssh session: told before libssh frees what the object points to
class SessionMember
{
    public:
        explicit SessionMember(std::function<void(SessionEnd)> on_end);
        ~SessionMember();

        SessionMember(const SessionMember &) = delete;
        SessionMember & operator=(const SessionMember &) = delete;

        // null leaves the session
        void join(ssh_session session);

        static void end_session(ssh_session session, SessionEnd end);

    private:
        std::function<void(SessionEnd)> _on_end;
};

} // namespace sihd::ssh

#endif
