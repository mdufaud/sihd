#ifndef __SIHD_CURL_UTILS_HPP__
#define __SIHD_CURL_UTILS_HPP__

#include <string>
#include <string_view>

#include <sihd/util/Result.hpp>
#include <sihd/util/ZStringView.hpp>

namespace sihd::curl
{

std::string version();

// an url as it can be written in a log or an error: userinfo masked, control characters escaped
std::string redact_url(std::string_view url);

sihd::util::Result<std::string> resolve_url(sihd::util::ZStringView base, sihd::util::ZStringView reference);

} // namespace sihd::curl

#endif
