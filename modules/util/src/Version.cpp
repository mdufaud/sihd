#include <fmt/format.h>

#include <sihd/util/Version.hpp>

namespace sihd::util
{

std::string Version::_parse_error(ErrorCode code, std::string_view str)
{
    if (code == ErrorCode::overflow)
        return fmt::format("version '{}' is over the limits: 64 bits per number, {} characters of identifiers",
                           str,
                           max_suffix_size);
    return fmt::format("cannot parse '{}' as a semantic version: expected major.minor.patch[-prerelease][+build]", str);
}

std::string Version::_identifiers_error(ErrorCode code, std::string_view prerelease, std::string_view build)
{
    if (code == ErrorCode::overflow)
        return fmt::format("pre-release '{}' and build '{}' are over {} characters",
                           prerelease,
                           build,
                           max_suffix_size);
    return fmt::format("pre-release '{}' and build '{}' are no semantic version identifiers", prerelease, build);
}

Result<void> Version::from_str(std::string_view str)
{
    const ErrorCode code = this->_parse(str);
    if (code != ErrorCode::none)
        return std::unexpected(Error(code, _parse_error(code, str)));
    return {};
}

std::string Version::str() const
{
    std::string text = fmt::format("{}.{}.{}", major, minor, patch);
    if (!this->prerelease().empty())
        text.append("-").append(this->prerelease());
    if (!this->build().empty())
        text.append("+").append(this->build());
    return text;
}

} // namespace sihd::util
