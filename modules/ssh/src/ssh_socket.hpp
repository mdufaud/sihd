#ifndef __SIHD_SSH_SRC_SSH_SOCKET_HPP__
#define __SIHD_SSH_SRC_SSH_SOCKET_HPP__

#include <libssh/libssh.h>

namespace sihd::ssh
{

// libssh opens its sockets inheritable: a started program would hold the connections of the process
void set_socket_not_inherited(socket_t fd);

} // namespace sihd::ssh

#endif
