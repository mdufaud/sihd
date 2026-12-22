#include <pcap.h>

#include <mutex>

#include <sihd/pcap/utils.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Result.hpp>

using namespace sihd::util;

namespace sihd::pcap::utils
{

SIHD_NEW_LOGGER("sihd::pcap::utils");

namespace
{
std::once_flag _init_once;
bool _is_init = false;

std::string name_or_empty(const char *name)
{
    return name != nullptr ? name : "";
}
} // namespace

std::string status_str(int code)
{
    return pcap_statustostr(code);
}

std::string version()
{
    return pcap_lib_version();
}

bool init(int opts)
{
    std::call_once(_init_once, [opts]() {
#if defined(PCAP_CHAR_ENC_UTF_8)
        int local_opts = opts;
        if (local_opts < 0)
            local_opts = PCAP_CHAR_ENC_UTF_8;
        char errbuf[PCAP_ERRBUF_SIZE];
        _is_init = pcap_init(local_opts, errbuf) == 0;
        if (_is_init == false)
            SIHD_LOG(error, "{}", errbuf);
#else
        (void)opts;
# if defined(__SIHD_WINDOWS__)
        _is_init = pcap_wsockinit() == 0;
# else
        _is_init = true;
# endif
#endif
    });
    return _is_init;
}

Result<void> lookupnet(ZStringView dev, uint32_t *ip, uint32_t *mask)
{
    static_assert(sizeof(bpf_u_int32) == sizeof(uint32_t));
    char errbuf[PCAP_ERRBUF_SIZE];
    int ret = pcap_lookupnet(dev.c_str(),
                             reinterpret_cast<bpf_u_int32 *>(ip),
                             reinterpret_cast<bpf_u_int32 *>(mask),
                             errbuf);
    if (ret != 0)
        return std::unexpected(Error(ErrorCode::not_found, "{}: {}", dev, errbuf));
    return {};
}

bool is_datalink(int dtl)
{
    return pcap_datalink_val_to_name(dtl) != nullptr;
}

std::string datalink_str(int dtl)
{
    return name_or_empty(pcap_datalink_val_to_name(dtl));
}

std::string datalink_desc(int dtl)
{
    return name_or_empty(pcap_datalink_val_to_description(dtl));
}

int datalink(ZStringView dtl)
{
    return pcap_datalink_name_to_val(dtl.c_str());
}

bool is_timestamp_type(int ts)
{
    return pcap_tstamp_type_val_to_name(ts) != nullptr;
}

std::string timestamp_type_str(int ts)
{
    return name_or_empty(pcap_tstamp_type_val_to_name(ts));
}

std::string timestamp_type_desc(int ts)
{
    return name_or_empty(pcap_tstamp_type_val_to_description(ts));
}

int timestamp_type(ZStringView ts)
{
    return pcap_tstamp_type_name_to_val(ts.c_str());
}

} // namespace sihd::pcap::utils
