#include "topics.hpp"

#include <sihd/util/build.hpp>

#include "mosquitto_include.hpp"

namespace sihd::mqtt::topics
{

namespace
{

// a first level wildcard never matches a level starting with '$'
bool excludes(std::string_view wildcard_side, std::string_view other)
{
    return (wildcard_side.starts_with('+') || wildcard_side.starts_with('#')) && other.starts_with('$');
}

} // namespace

bool is_valid_filter(const std::string & filter)
{
    // an embedded NUL would cut the filter on its way to libmosquitto
    if (filter.empty() || filter.find('\0') != std::string::npos)
        return false;
    // shared subscription: the messages come on the topics without this prefix, none would match
    if (filter.starts_with("$share/"))
        return false;
    return mosquitto_validate_utf8(filter.c_str(), static_cast<int>(filter.size())) == MOSQ_ERR_SUCCESS
           && mosquitto_sub_topic_check(filter.c_str()) == MOSQ_ERR_SUCCESS;
}

bool filters_overlap(std::string_view first, std::string_view second)
{
    if (excludes(first, second) || excludes(second, first))
        return false;

    while (true)
    {
        const std::string_view first_level = first.substr(0, first.find('/'));
        const std::string_view second_level = second.substr(0, second.find('/'));

        if (first_level == "#" || second_level == "#")
            return true;
        if (first_level != second_level && first_level != "+" && second_level != "+")
            return false;

        const bool first_ends = first_level.size() == first.size();
        const bool second_ends = second_level.size() == second.size();
        if (first_ends && second_ends)
            return true;

        if (!first_ends)
            first.remove_prefix(first_level.size() + 1);
        if (!second_ends)
            second.remove_prefix(second_level.size() + 1);

        // "a/#" also matches its parent level "a"
        if (first_ends)
            return second == "#";
        if (second_ends)
            return first == "#";
    }
}

} // namespace sihd::mqtt::topics
