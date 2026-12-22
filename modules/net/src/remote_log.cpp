#include "remote_log.hpp"

#include <string>

#include <sihd/util/Logger.hpp>
#include <sihd/util/str.hpp>

using namespace sihd::util;

namespace sihd::net
{

void log_remote_record(const LoggerRecord & record)
{
    LogInfo info = record.log_info();
    const std::string source = str::escape_control(info.source);
    info.source = source;
    info.thread_name = str::escape_control(info.thread_name);
    LoggerManager::log(info, str::escape_control(record.message()));
}

} // namespace sihd::net
