#include <sihd/sys/Impersonation.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Result.hpp>

using enum sihd::util::ErrorCode;
using namespace sihd::util;

// per-thread identity switch is linux-only: emscripten has no syscall(), apple/bsd no setresuid -> no-op
#if defined(__SIHD_LINUX__) && !defined(__SIHD_EMSCRIPTEN__)

# define SIHD_IMPERSONATION_SETRES

# include <grp.h>
# include <sys/syscall.h>
# include <unistd.h>

# include <cerrno>
# include <span>
# include <vector>

// libc setresuid/setresgid/setgroups are process-wide (glibc setxid, musl __synccall): raw syscalls stay per-thread
# if defined(SYS_setresuid32)
#  define SIHD_SYS_SETRESUID SYS_setresuid32
#  define SIHD_SYS_SETRESGID SYS_setresgid32
#  define SIHD_SYS_SETGROUPS SYS_setgroups32
# else
#  define SIHD_SYS_SETRESUID SYS_setresuid
#  define SIHD_SYS_SETRESGID SYS_setresgid
#  define SIHD_SYS_SETGROUPS SYS_setgroups
# endif

#endif

namespace sihd::sys
{

SIHD_LOGGER;

#if defined(SIHD_IMPERSONATION_SETRES)

namespace
{

constexpr uid_t keep_uid = static_cast<uid_t>(-1);
constexpr gid_t keep_gid = static_cast<gid_t>(-1);

// only the effective id moves: real and saved ids stay untouched, which keeps the switch reversible
bool set_thread_euid(uid_t uid)
{
    return syscall(SIHD_SYS_SETRESUID, keep_uid, uid, keep_uid) == 0;
}

bool set_thread_egid(gid_t gid)
{
    return syscall(SIHD_SYS_SETRESGID, keep_gid, gid, keep_gid) == 0;
}

bool set_thread_groups(std::span<const gid_t> groups)
{
    return syscall(SIHD_SYS_SETGROUPS, groups.size(), groups.data()) == 0;
}

Result<std::vector<gid_t>> thread_groups()
{
    const int total = getgroups(0, nullptr);
    std::vector<gid_t> groups(total > 0 ? total : 0);
    if (total < 0 || getgroups(total, groups.data()) != total)
        return std::unexpected(Error::from_errno("could not read the supplementary groups"));
    return groups;
}

bool holds_uid(uid_t uid)
{
    uid_t real = 0;
    uid_t effective = 0;
    uid_t saved = 0;
    return getresuid(&real, &effective, &saved) == 0 && (uid == real || uid == effective || uid == saved);
}

} // namespace

struct Impersonation::Impl
{
        uid_t previous_uid = 0;
        gid_t previous_gid = 0;
        std::vector<gid_t> previous_groups;
        bool groups_changed = false;
        bool active = false;
};

Impersonation::Impersonation(): _impl(std::make_unique<Impl>()) {}

Impersonation::~Impersonation()
{
    if (_impl->active)
    {
        auto reverted = this->revert();
        if (SIHD_UNEXPECTED_LOG(reverted))
            SIHD_LOG(critical, "Impersonation: thread is left impersonating uid {}", geteuid());
    }
}

Result<void> Impersonation::impersonate_as(const user::UserId & user_id, const user::GroupId & group_id)
{
    if (_impl->active)
        return std::unexpected(Error(not_initialized, "already impersonating"));
    if (!user_id.valid() || !group_id.valid())
        return std::unexpected(Error(invalid_argument, "invalid user or group id"));

    auto previous_groups = thread_groups();
    SIHD_UNEXPECTED_RETURN(previous_groups);
    const uid_t uid = user_id.native();
    const gid_t gid = group_id.native();
    _impl->previous_uid = geteuid();
    _impl->previous_gid = getegid();
    _impl->previous_groups = std::move(*previous_groups);

    // groups first: dropping the effective uid removes the right to change them
    _impl->groups_changed = set_thread_groups({&gid, 1});
    // without the right to change them, only an identity already held is reachable
    if (!_impl->groups_changed && (errno != EPERM || !holds_uid(uid)))
        return std::unexpected(Error::from_errno("could not set the groups to {}", gid));
    _impl->active = true;

    Result<void> switched;
    if (!set_thread_egid(gid))
        switched = std::unexpected(Error::from_errno("could not set group {}", gid));
    else if (!set_thread_euid(uid))
        switched = std::unexpected(Error::from_errno("could not set user {}", uid));
    if (switched.has_value())
        return {};

    auto restored = this->revert();
    SIHD_UNEXPECTED_RETURN_CTX(restored, "{}", switched.error().message);
    return switched;
}

Result<void> Impersonation::revert()
{
    if (!_impl->active)
        return std::unexpected(Error(not_initialized, "not impersonating"));

    // uid first: the saved uid is what grants the right to restore the groups
    if (!set_thread_euid(_impl->previous_uid))
        return std::unexpected(Error::from_errno("could not restore user {}", _impl->previous_uid));
    if (!set_thread_egid(_impl->previous_gid))
        return std::unexpected(Error::from_errno("could not restore group {}", _impl->previous_gid));
    if (_impl->groups_changed && !set_thread_groups(_impl->previous_groups))
        return std::unexpected(Error::from_errno("could not restore the supplementary groups"));
    _impl->active = false;
    return {};
}

bool Impersonation::impersonating() const
{
    return _impl->active;
}

#else

struct Impersonation::Impl
{
};

Impersonation::Impersonation(): _impl(std::make_unique<Impl>()) {}

Impersonation::~Impersonation() = default;

Result<void> Impersonation::impersonate_as([[maybe_unused]] const user::UserId & user_id,
                                           [[maybe_unused]] const user::GroupId & group_id)
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

Result<void> Impersonation::revert()
{
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

bool Impersonation::impersonating() const
{
    return false;
}

#endif

Result<void> Impersonation::impersonate_with_credentials([[maybe_unused]] ZStringView user_name,
                                                         [[maybe_unused]] std::string_view password,
                                                         [[maybe_unused]] ZStringView domain)
{
    // unix authenticates through PAM, not through the identity switch: see impersonate_as
    return std::unexpected(Error(not_supported, "not supported on this platform"));
}

} // namespace sihd::sys
