#ifndef __SIHD_SSH_SRC_CHANNEL_INPUT_HPP__
#define __SIHD_SSH_SRC_CHANNEL_INPUT_HPP__

#include <cstddef>

namespace sihd::ssh
{

// input a process has not read yet: past it the client waits
constexpr size_t max_pending_input = 1024 * 1024;

} // namespace sihd::ssh

#endif
