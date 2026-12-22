#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

#include <sihd/util/Url.hpp>
#include <sihd/util/str.hpp>

namespace sihd::util
{

namespace
{

bool is_unreserved(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'
           || c == '.' || c == '~';
}

constexpr std::string_view hex_chars = "0123456789ABCDEF";

// schemes whose path may be digits only, never a host name
constexpr std::array<std::string_view, 8> opaque_schemes =
    {"data", "fax", "geo", "mailto", "news", "sms", "tel", "urn"};

bool is_port_after_host(std::string_view host, std::string_view rest)
{
    if (std::ranges::any_of(opaque_schemes, [host](std::string_view scheme) { return str::iequals(host, scheme); }))
        return false;
    const std::string_view digits = rest.substr(0, rest.find_first_of("/?#"));
    if (digits.empty() || digits.find_first_not_of("0123456789") != std::string_view::npos)
        return false;
    const auto port = str::convert_from_string<uint16_t>(digits);
    return port.has_value() && *port != 0;
}

} // namespace

Url::Url(std::string_view url)
{
    auto decoded = this->decode(url);
    if (!decoded)
        throw std::runtime_error(decoded.error().message);
}

Result<void> Url::decode(std::string_view url)
{
    Url decoded;
    std::string_view remainder = url;

    // 1. Extract scheme: ALPHA *( ALPHA / DIGIT / "+" / "-" / "." ) ":", unless it is "host:port"
    bool host_port = false;
    auto colon = remainder.find(':');
    if (colon != std::string_view::npos && colon > 0)
    {
        auto potential = remainder.substr(0, colon);
        bool valid = (potential[0] >= 'A' && potential[0] <= 'Z') || (potential[0] >= 'a' && potential[0] <= 'z');
        for (size_t i = 1; valid && i < potential.size(); ++i)
        {
            char ch = potential[i];
            valid = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '+'
                    || ch == '-' || ch == '.';
        }
        host_port = valid && is_port_after_host(potential, remainder.substr(colon + 1));
        if (valid && !host_port)
        {
            decoded.scheme = std::string(potential);
            remainder = remainder.substr(colon + 1);
        }
    }

    // 2. Authority (optional) — "//" authority, or a bare "host:port"
    if (host_port || remainder.starts_with("//"))
    {
        decoded.has_authority = !host_port;
        if (!host_port)
            remainder.remove_prefix(2);

        auto auth_end = remainder.find_first_of("/?#");
        std::string_view authority = remainder.substr(0, auth_end);
        remainder = (auth_end != std::string_view::npos) ? remainder.substr(auth_end) : std::string_view {};

        auto at = authority.rfind('@');
        if (at != std::string_view::npos)
        {
            decoded.userinfo = std::string(authority.substr(0, at));
            authority = authority.substr(at + 1);
        }

        std::string_view port_text;
        if (!authority.empty() && authority[0] == '[')
        {
            auto bracket = authority.find(']');
            if (bracket != std::string_view::npos)
            {
                decoded.host = std::string(authority.substr(1, bracket - 1));
                authority = authority.substr(bracket + 1);
                if (!authority.empty() && authority[0] == ':')
                    port_text = authority.substr(1);
            }
        }
        else
        {
            // more than one ':' is a bare ipv6 host, not a port separator
            auto port_colon = authority.rfind(':');

            if (port_colon != std::string_view::npos && authority.find(':') == port_colon)
            {
                port_text = authority.substr(port_colon + 1);
                authority = authority.substr(0, port_colon);
            }
            decoded.host = std::string(authority);
        }

        // "host:" is valid and has no port (RFC 3986 3.2.3)
        if (!port_text.empty())
        {
            const auto port = str::convert_from_string<uint16_t>(port_text);
            // the conversion takes a sign and stops at the first character that is no digit
            if (!port || port_text.find_first_not_of("0123456789") != std::string_view::npos)
                return std::unexpected(Error(ErrorCode::invalid_argument, "invalid url port: '{}'", port_text));
            decoded.port = *port;
        }
    }

    if (!remainder.empty())
    {
        auto frag_pos = remainder.find('#');
        if (frag_pos != std::string_view::npos)
        {
            decoded.fragment = std::string(remainder.substr(frag_pos + 1));
            remainder = remainder.substr(0, frag_pos);
        }

        auto query_pos = remainder.find('?');
        if (query_pos != std::string_view::npos)
        {
            std::string_view query_str = remainder.substr(query_pos + 1);
            decoded.path = std::string(remainder.substr(0, query_pos));
            for (const auto & param : str::split(query_str, "&"))
            {
                auto [key, value] = str::split_pair(param, "=");
                if (!key.empty())
                    decoded.query_params[Url::str_decode(key)] = Url::str_decode(value);
            }
        }
        else
            decoded.path = std::string(remainder);
    }

    if (decoded.has_authority && decoded.path.empty())
        decoded.path = "/";
    *this = std::move(decoded);
    return {};
}

std::string Url::str_encode(std::string_view str)
{
    std::string result;
    result.reserve(str.size() * 3);
    for (unsigned char c : str)
    {
        if (is_unreserved(c))
            result += static_cast<char>(c);
        else
        {
            result += '%';
            result += hex_chars[(c >> 4) & 0xF];
            result += hex_chars[c & 0xF];
        }
    }
    return result;
}

std::string Url::str_decode(std::string_view str)
{
    std::string result;
    result.reserve(str.size());
    for (size_t i = 0; i < str.size(); ++i)
    {
        if (str[i] == '%' && i + 2 < str.size())
        {
            int hi = str::hex_digit(str[i + 1]);
            int lo = str::hex_digit(str[i + 2]);
            if (hi >= 0 && lo >= 0)
            {
                result += static_cast<char>((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        result += str[i];
    }
    return result;
}

std::string Url::encode() const
{
    std::string result;
    if (!scheme.empty())
    {
        result += scheme;
        result += ':';
    }
    const bool host_port = !has_authority && scheme.empty() && !host.empty() && port != 0;
    if (has_authority || host_port)
    {
        if (has_authority)
            result += "//";
        if (!userinfo.empty())
        {
            result += userinfo;
            result += '@';
        }

        if (host.find(':') != std::string::npos)
        {
            result += '[';
            result += host;
            result += ']';
        }
        else
            result += host;
        if (port != 0)
        {
            result += ':';
            result += std::to_string(port);
        }
    }
    result += path;
    if (!query_params.empty())
    {
        result += '?';
        bool first = true;
        for (const auto & [key, value] : query_params)
        {
            if (!first)
                result += '&';

            result += Url::str_encode(key);
            result += '=';
            result += Url::str_encode(value);
            first = false;
        }
    }

    if (!fragment.empty())
    {
        result += '#';
        result += fragment;
    }
    return result;
}

} // namespace sihd::util
