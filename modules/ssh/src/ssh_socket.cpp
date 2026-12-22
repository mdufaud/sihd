#include "ssh_socket.hpp"

#include <sihd/sys/platform.hpp>

#if defined(__SIHD_WINDOWS__)
# include <windows.h>
#else
# include <fcntl.h>
#endif

namespace sihd::ssh
{

void set_socket_not_inherited(socket_t fd)
{
    if (fd == SSH_INVALID_SOCKET)
        return;
#if defined(__SIHD_WINDOWS__)
    SetHandleInformation(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(fd)), HANDLE_FLAG_INHERIT, 0);
#else
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
}

} // namespace sihd::ssh
