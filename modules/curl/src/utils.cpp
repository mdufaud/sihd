#include <expected>
#include <memory>

#include <curl/curl.h>

#include <sihd/curl/utils.hpp>
#include <sihd/util/str.hpp>

#include "impl.hpp"

using namespace sihd::util;

namespace sihd::curl
{

namespace
{

struct UrlFree
{
        void operator()(CURLU *url) const { curl_url_cleanup(url); }
};

struct CurlFree
{
        void operator()(char *str) const { curl_free(str); }
};

} // namespace

std::string version()
{
    const char *version_str = curl_version();
    return version_str != nullptr ? version_str : "";
}

std::string redact_url(std::string_view url)
{
    size_t start = url.find("://");
    // a "://" after the first '/' belongs to the path or the query of an url without scheme
    start = (start != std::string_view::npos && url.find_first_of("/?#") == start + 1) ? start + 3 : 0;
    const std::string_view authority = url.substr(start, url.find_first_of("/?#", start) - start);
    const size_t at = authority.rfind('@');
    if (at == std::string_view::npos)
        return str::escape_control(url);
    return str::escape_control(fmt::format("{}***{}", url.substr(0, start), url.substr(start + at)));
}

Result<std::string> resolve_url(ZStringView base, ZStringView reference)
{
    std::unique_ptr<CURLU, UrlFree> url(curl_url());
    if (url == nullptr)
        return std::unexpected(Error(ErrorCode::out_of_memory, "cannot allocate a curl url"));
    if (curl_url_set(url.get(), CURLUPART_URL, base.c_str(), CURLU_GUESS_SCHEME) != CURLUE_OK)
        return std::unexpected(Error(ErrorCode::invalid_argument, "invalid base url '{}'", redact_url(base)));
    if (curl_url_set(url.get(), CURLUPART_URL, reference.c_str(), 0) != CURLUE_OK)
        return std::unexpected(Error(ErrorCode::invalid_argument, "invalid url reference '{}'", redact_url(reference)));
    char *resolved = nullptr;
    if (curl_url_get(url.get(), CURLUPART_URL, &resolved, 0) != CURLUE_OK)
        return std::unexpected(Error(ErrorCode::io_error, "cannot rebuild the url"));
    return std::string(std::unique_ptr<char, CurlFree>(resolved).get());
}

std::vector<std::string> slist_lines(const curl_slist *list)
{
    std::vector<std::string> lines;
    for (const curl_slist *each = list; each != nullptr; each = each->next)
        lines.emplace_back(each->data);
    return lines;
}

} // namespace sihd::curl
