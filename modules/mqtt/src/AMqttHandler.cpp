#include <sihd/mqtt/AMqttHandler.hpp>

using namespace sihd::util;

namespace sihd::mqtt
{

void AMqttHandler::on_connect() {}

void AMqttHandler::on_disconnect() {}

void AMqttHandler::on_subscribe([[maybe_unused]] std::string_view filter, [[maybe_unused]] const Result<void> & result)
{
}

} // namespace sihd::mqtt
