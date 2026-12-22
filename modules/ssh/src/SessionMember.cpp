#include "SessionMember.hpp"

#include <mutex>
#include <unordered_map>
#include <vector>

namespace sihd::ssh
{

namespace
{

struct Registry
{
        std::mutex mutex;
        std::unordered_map<SessionMember *, ssh_session> sessions;
};

Registry & registry()
{
    // never destroyed: a static session can end after it
    static Registry *instance = new Registry();
    return *instance;
}

} // namespace

SessionMember::SessionMember(std::function<void(SessionEnd)> on_end): _on_end(std::move(on_end)) {}

SessionMember::~SessionMember()
{
    this->join(nullptr);
}

void SessionMember::join(ssh_session session)
{
    std::lock_guard lock(registry().mutex);
    if (session == nullptr)
        registry().sessions.erase(this);
    else
        registry().sessions[this] = session;
}

void SessionMember::end_session(ssh_session session, SessionEnd end)
{
    std::vector<SessionMember *> members;
    {
        std::lock_guard lock(registry().mutex);
        for (const auto & [member, member_session] : registry().sessions)
        {
            if (member_session == session)
                members.push_back(member);
        }
    }
    for (SessionMember *member : members)
        member->_on_end(end);
}

} // namespace sihd::ssh
