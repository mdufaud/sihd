#include "lws.hpp"

#include <cstring>

namespace sihd::http
{

void enable_lws_tls(struct lws_context_creation_info & info)
{
    // the end of the last TLS context runs OPENSSL_cleanup, final for the whole process: this one never ends
    [[maybe_unused]] static struct lws_context *kept_context = [] {
        struct lws_context_creation_info kept_info;
        memset(&kept_info, 0, sizeof(kept_info));
        kept_info.port = CONTEXT_PORT_NO_LISTEN;
        kept_info.gid = -1;
        kept_info.uid = -1;
        kept_info.options = LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT;
        return lws_create_context(&kept_info);
    }();
    info.options |= LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT;
}

} // namespace sihd::http
