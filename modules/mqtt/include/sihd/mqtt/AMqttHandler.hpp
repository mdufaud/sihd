#ifndef __SIHD_MQTT_AMQTTHANDLER_HPP__
#define __SIHD_MQTT_AMQTTHANDLER_HPP__

#include <string_view>

#include <sihd/mqtt/Message.hpp>
#include <sihd/util/Result.hpp>

namespace sihd::mqtt
{

// hooks run on the thread calling MqttClient::loop()
class AMqttHandler
{
    public:
        AMqttHandler() = default;
        virtual ~AMqttHandler() = default;

        AMqttHandler(const AMqttHandler &) = delete;
        AMqttHandler & operator=(const AMqttHandler &) = delete;

        virtual void on_connect();
        virtual void on_message(const Message & message) = 0;
        virtual void on_disconnect();
        virtual void on_subscribe(std::string_view filter, const sihd::util::Result<void> & result);
};

} // namespace sihd::mqtt

#endif
