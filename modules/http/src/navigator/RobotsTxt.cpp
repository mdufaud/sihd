#include <sihd/curl/utils.hpp>
#include <sihd/http/Navigator.hpp>
#include <sihd/http/navigator/RobotsTxt.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/str.hpp>

using namespace sihd::util;

namespace sihd::http
{

SIHD_LOGGER;

RobotsTxt::RobotsTxt() = default;
RobotsTxt::~RobotsTxt() = default;

bool RobotsTxt::fetch(std::string_view base_url, Navigator & nav)
{
    if (_fetched && _base_url != base_url)
        this->clear();
    if (_fetched && is_valid())
        return true;

    std::string url = fmt::format("{}/robots.txt", base_url);
    auto resp = nav.get(url);
    if (!resp.has_value() || resp->status() != 200)
    {
        SIHD_LOG(debug, "RobotsTxt: fetch failed for {}", sihd::curl::redact_url(url));
        return false;
    }

    parse(resp->content().cpp_str());
    _base_url = base_url;
    _fetched = true;
    _fetched_at = std::chrono::steady_clock::now();
    return true;
}

namespace
{

std::string to_lower_str(std::string_view sv)
{
    std::string lowered {sv};
    return str::to_lower(lowered);
}

} // namespace

void RobotsTxt::parse(std::string_view content)
{
    this->clear();

    // a user-agent line after a rule of the group starts another group, nothing else does
    bool group_has_rules = true;

    for (const auto & line_buf : str::split(content, "\n"))
    {
        std::string_view line = str::trim(line_buf);
        line = str::trim(line.substr(0, line.find('#')));

        const auto colon = line.find(':');
        if (colon == std::string_view::npos)
            continue;

        const std::string key = to_lower_str(str::trim(line.substr(0, colon)));
        const std::string_view value = str::trim(line.substr(colon + 1));

        if (key == "user-agent")
        {
            if (group_has_rules)
                _groups.emplace_back();
            group_has_rules = false;

            std::vector<size_t> & groups = _agents[to_lower_str(value)];
            if (groups.empty() || groups.back() != _groups.size() - 1)
                groups.push_back(_groups.size() - 1);
        }
        else if (_groups.empty())
            continue;
        else if (key == "disallow" || key == "allow")
        {
            group_has_rules = true;
            _groups.back().rules.push_back(Rule {key == "allow", std::string(value)});
        }
        else if (key == "crawl-delay")
        {
            group_has_rules = true;
            if (const auto delay = str::convert_from_string<long>(value))
                _groups.back().crawl_delay_s = *delay;
            else
                SIHD_LOG(warning, "RobotsTxt: invalid crawl-delay value: {}", str::escape_control(value));
        }
    }
}

void RobotsTxt::clear()
{
    _agents.clear();
    _groups.clear();
    _fetched = false;
}

const std::vector<size_t> *RobotsTxt::find_groups(std::string_view user_agent) const
{
    std::string ua = to_lower_str(user_agent);

    auto it = _agents.find(ua);
    if (it != _agents.end())
        return &it->second;

    auto wit = _agents.find("*");
    if (wit != _agents.end())
        return &wit->second;

    return nullptr;
}

bool RobotsTxt::is_allowed(std::string_view user_agent, std::string_view path) const
{
    const std::vector<size_t> *groups = find_groups(user_agent);
    if (groups == nullptr)
        return true; // no rules → allowed

    // RFC 9309: longest matching rule wins; allow beats disallow on equal length
    int best_len = -1;
    bool best_allow = true;

    for (const size_t group : *groups)
    {
        for (const auto & rule : _groups[group].rules)
        {
            if (rule.path.empty())
            {
                if (!rule.allow)
                {
                    if (best_len < 0)
                    {
                        best_len = 0;
                        best_allow = true;
                    }
                }
                continue;
            }

            if (path.starts_with(rule.path))
            {
                int len = static_cast<int>(rule.path.size());
                if (len > best_len || (len == best_len && rule.allow))
                {
                    best_len = len;
                    best_allow = rule.allow;
                }
            }
        }
    }

    return best_allow;
}

std::optional<long> RobotsTxt::crawl_delay(std::string_view user_agent) const
{
    std::optional<long> delay;
    const std::vector<size_t> *groups = find_groups(user_agent);
    if (groups == nullptr)
        return delay;
    for (const size_t group : *groups)
    {
        if (_groups[group].crawl_delay_s)
            delay = _groups[group].crawl_delay_s;
    }
    return delay;
}

bool RobotsTxt::is_valid() const
{
    if (!_fetched)
        return false;
    auto now = std::chrono::steady_clock::now();
    return (now - _fetched_at) < _ttl;
}

void RobotsTxt::set_ttl(std::chrono::seconds ttl)
{
    _ttl = ttl;
}

} // namespace sihd::http
