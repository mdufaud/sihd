#include "child_stderr.hpp"

#include <unistd.h>

#include <array>
#include <charconv>

namespace sihd::sys::internal
{

void child_write_stderr(std::string_view message)
{
    [[maybe_unused]] const ssize_t written = ::write(STDERR_FILENO, message.data(), message.size());
}

void child_write_stderr_errno(std::string_view message, int err)
{
    std::array<char, 16> digits;
    const auto [end, ec] = std::to_chars(digits.data(), digits.data() + digits.size(), err);
    child_write_stderr(message);
    child_write_stderr(": errno ");
    child_write_stderr(std::string_view(digits.data(), end));
    child_write_stderr("\n");
}

} // namespace sihd::sys::internal
