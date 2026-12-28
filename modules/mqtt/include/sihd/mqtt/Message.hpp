#ifndef __SIHD_MQTT_MESSAGE_HPP__
#define __SIHD_MQTT_MESSAGE_HPP__

#include <string_view>

#include <sihd/mqtt/Properties.hpp>
#include <sihd/util/ArrayView.hpp>

namespace sihd::mqtt
{

enum class Qos
{
    at_most_once = 0,
    at_least_once = 1,
    exactly_once = 2
};

// topic and payload are views valid during the hook only, properties owns its data
struct Message
{
        std::string_view topic;
        sihd::util::ArrByteView payload;
        Qos qos = Qos::at_most_once;
        bool retain = false;
        // empty in 3.1.1
        Properties properties = {};
};

} // namespace sihd::mqtt

#endif
