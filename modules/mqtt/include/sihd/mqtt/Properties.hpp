#ifndef __SIHD_MQTT_PROPERTIES_HPP__
#define __SIHD_MQTT_PROPERTIES_HPP__

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <sihd/util/Duration.hpp>

namespace sihd::mqtt
{

// MQTT 5 message properties, an empty field is not sent
struct Properties
{
        // lifetime left on the broker, sent in seconds, rounded up
        std::optional<sihd::util::Duration> message_expiry = {};
        // topic the receiver answers on
        std::string response_topic = {};
        // given back with the answer to match it to its request
        std::vector<uint8_t> correlation_data = {};
        // of the payload, free text (MIME type by convention)
        std::string content_type = {};
        // name and value, in order, a name may repeat
        std::vector<std::pair<std::string, std::string>> user_properties = {};

        bool operator==(const Properties &) const = default;
};

} // namespace sihd::mqtt

#endif
