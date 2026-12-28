#ifndef __SIHD_MQTT_TOPICS_HPP__
#define __SIHD_MQTT_TOPICS_HPP__

#include <string>
#include <string_view>

namespace sihd::mqtt::topics
{

bool is_valid_filter(const std::string & filter);

// true when a topic matches both: given a topic as one side, this is the filter match
bool filters_overlap(std::string_view first, std::string_view second);

} // namespace sihd::mqtt::topics

#endif
