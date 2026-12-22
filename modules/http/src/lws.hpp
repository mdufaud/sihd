// Wrapper for libwebsockets.h: it wraps everything in extern "C" then includes <stdint.h>,
// which clang-21 maps to built-in C++ module imports - forbidden inside extern "C"
#ifndef __SIHD_HTTP_SRC_LWS_HPP__
#define __SIHD_HTTP_SRC_LWS_HPP__

#ifdef __clang__
# pragma clang diagnostic push
# pragma clang diagnostic ignored "-Wmodule-import-in-extern-c"
#endif
#include <libwebsockets.h>
#ifdef __clang__
# pragma clang diagnostic pop
#endif

namespace sihd::http
{

void enable_lws_tls(struct lws_context_creation_info & info);

} // namespace sihd::http

#endif
