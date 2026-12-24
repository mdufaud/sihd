#include <sihd/gps/Locator.hpp>
#include <sihd/util/Logger.hpp>

namespace sihd::gps
{

SIHD_LOGGER;

bool Locator::_locate()
{
    SIHD_LOG(error, "Locator: not supported on this platform");
    return false;
}

} // namespace sihd::gps
