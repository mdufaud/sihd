#include "wait.hpp"

#include <sihd/sys/Poll.hpp>

#include "deadline.hpp"

using namespace sihd::util;

namespace sihd::sys::internal
{

namespace
{

Result<void> wait(Poll & poll, Duration timeout)
{
    poll.poll(poll_milliseconds(timeout));
    if (poll.polling_error())
        return std::unexpected(Error(ErrorCode::io_error, "could not poll"));
    if (poll.polling_timeout())
        return std::unexpected(Error(ErrorCode::timeout, "timed out"));
    return {};
}

} // namespace

Result<void> wait_readable(int fd, Duration timeout)
{
    Poll poll(1);
    poll.set_read_fd(fd);
    return wait(poll, timeout);
}

Result<void> wait_writable(int fd, Duration timeout)
{
    Poll poll(1);
    poll.set_write_fd(fd);
    return wait(poll, timeout);
}

} // namespace sihd::sys::internal
