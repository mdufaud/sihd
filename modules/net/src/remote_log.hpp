#ifndef __SIHD_NET_REMOTE_LOG_HPP__
#define __SIHD_NET_REMOTE_LOG_HPP__

#include <sihd/net/LoggerRecord.hpp>

namespace sihd::net
{

// the sender's texts are untrusted: no control byte of theirs reaches a local sink
void log_remote_record(const LoggerRecord & record);

} // namespace sihd::net

#endif
