#include <algorithm>
#include <cstring>
#include <utility>

#include <sihd/curl/utils.hpp>
#include <sihd/http/scheme.hpp>
#include <sihd/net/ip.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/str.hpp>

#include "NavigatorImpl.hpp"

using namespace sihd::util;

namespace sihd::http
{

SIHD_LOGGER;

namespace
{

constexpr size_t ws_max_message_size = 1024 * 1024;

// a user hook runs inside lws's C frames: false closes the connection
template <typename Fn>
bool run_hook(struct lws *wsi, Fn && fn)
{
    try
    {
        fn();
        return true;
    }
    catch (const std::exception & error)
    {
        SIHD_LOG(error, "Navigator: WebSocket hook threw: {}", str::escape_control(error.what()));
    }
    catch (...)
    {
        SIHD_LOG(error, "Navigator: WebSocket hook threw");
    }
    lws_close_reason(wsi, LWS_CLOSE_STATUS_UNEXPECTED_CONDITION, nullptr, 0);
    return false;
}

} // namespace

void Navigator::Impl::WsState::LwsContextFree::operator()(struct lws_context *context) const
{
    lws_context_destroy(context);
}

int Navigator::Impl::ws_lws_callback(struct lws *wsi,
                                     enum lws_callback_reasons reason,
                                     void *user,
                                     void *in,
                                     size_t len)
{
    Navigator::Impl *impl = static_cast<Navigator::Impl *>(user);
    // this one comes with no session: only the context knows the navigator
    if (reason == LWS_CALLBACK_EVENT_WAIT_CANCELLED)
        impl = static_cast<Navigator::Impl *>(lws_context_user(lws_get_context(wsi)));
    if (impl == nullptr)
        return 0;

    const std::thread::id previous_thread = impl->ws.callback_thread.exchange(std::this_thread::get_id());
    Defer restore_thread([impl, previous_thread] { impl->ws.callback_thread = previous_thread; });

    switch (reason)
    {
        case LWS_CALLBACK_CLIENT_ESTABLISHED:
        {
            SIHD_LOG(debug, "Navigator: WebSocket connection established");
            {
                auto lock = impl->ws.waitable.guard();
                impl->ws.wsi = wsi;
                impl->ws.connected = true;
                impl->ws.handshake_done = true;
                ++impl->ws.established_count;
            }
            impl->ws.waitable.notify_all();

            const lws_protocols *proto = lws_get_protocol(wsi);
            if (impl->owner->on_ws_open && proto != nullptr
                && !run_hook(wsi, [&] { impl->owner->on_ws_open(proto->name); }))
            {
                auto lock = impl->ws.waitable.guard();
                impl->ws.close_requested = true;
                impl->ws.close_status = LWS_CLOSE_STATUS_UNEXPECTED_CONDITION;
                impl->ws.connected = false;
            }

            // lws reports no CLIENT_CLOSED for a -1 returned from here: close from the writeable callback
            {
                auto lock = impl->ws.waitable.guard();
                if (impl->ws.close_requested)
                    lws_callback_on_writable(wsi);
            }
            break;
        }
        case LWS_CALLBACK_CLIENT_RECEIVE:
        {
            if (const int status = impl->ws_receive(wsi, static_cast<const char *>(in), len); status != 0)
                return status;
            return impl->ws_close_if_requested(wsi) ? -1 : 0;
        }
        case LWS_CALLBACK_CLIENT_WRITEABLE:
        {
            if (impl->ws_close_if_requested(wsi))
                return -1;

            auto lock = impl->ws.waitable.guard();
            if (!impl->ws.send_queue.empty())
            {
                auto & msg = impl->ws.send_queue.front();
                size_t data_len = msg.data.size();

                std::vector<uint8_t> buf(LWS_PRE + data_len);
                std::memcpy(buf.data() + LWS_PRE, msg.data.data(), data_len);

                enum lws_write_protocol proto = msg.binary ? LWS_WRITE_BINARY : LWS_WRITE_TEXT;
                int written = lws_write(wsi, buf.data() + LWS_PRE, data_len, proto);

                impl->ws.send_queue.pop();

                if (written < 0)
                {
                    SIHD_LOG(error, "Navigator: WebSocket write failed");
                    return -1;
                }

                if (!impl->ws.send_queue.empty())
                    lws_callback_on_writable(wsi);
            }
            break;
        }
        case LWS_CALLBACK_EVENT_WAIT_CANCELLED:
        {
            auto lock = impl->ws.waitable.guard();
            if (impl->ws.connected && impl->ws.wsi != nullptr && !impl->ws.send_queue.empty())
                lws_callback_on_writable(impl->ws.wsi);
            break;
        }
        case LWS_CALLBACK_CLIENT_CONNECTION_ERROR:
        {
            const char *error_msg = (in != nullptr) ? static_cast<const char *>(in) : "unknown error";
            {
                auto lock = impl->ws.waitable.guard();
                if (impl->ws.connect_error.empty())
                    impl->ws.connect_error = str::escape_control(error_msg);
                impl->ws.wsi = nullptr;
                impl->ws.connected = false;
                impl->ws.handshake_done = true;
                impl->ws.ended = true;
            }
            impl->ws.waitable.notify_all();
            break;
        }
        case LWS_CALLBACK_CLIENT_CLOSED:
        {
            SIHD_LOG(debug, "Navigator: WebSocket connection closed");
            {
                auto lock = impl->ws.waitable.guard();
                impl->ws.wsi = nullptr;
                impl->ws.connected = false;
                impl->ws.ended = true;
            }
            if (impl->owner->on_ws_close)
                run_hook(wsi, [&] { impl->owner->on_ws_close(); });
            break;
        }
        case LWS_CALLBACK_WS_PEER_INITIATED_CLOSE:
        {
            uint16_t close_code = 0;
            std::string_view close_reason;
            if (len >= 2)
            {
                close_code = static_cast<uint16_t>((static_cast<uint8_t *>(in)[0] << 8)
                                                   | static_cast<uint8_t *>(in)[1]);
                if (len > 2)
                    close_reason = std::string_view(static_cast<const char *>(in) + 2, len - 2);
            }
            // the peer closes anyway: a throwing hook changes nothing
            if (impl->owner->on_ws_peer_close)
                run_hook(wsi, [&] { impl->owner->on_ws_peer_close(close_code, close_reason); });
            break;
        }
        default:
            break;
    }

    return 0;
}

bool Navigator::Impl::ws_close_if_requested(struct lws *wsi)
{
    auto lock = ws.waitable.guard();
    if (!ws.close_requested)
        return false;
    lws_close_reason(wsi, ws.close_status, nullptr, 0);
    return true;
}

int Navigator::Impl::ws_receive(struct lws *wsi, const char *in, size_t len)
{
    if (ws.rx_message.size() + len > ws_max_message_size)
    {
        SIHD_LOG(error, "Navigator: WebSocket message over {} bytes", ws_max_message_size);
        lws_close_reason(wsi, LWS_CLOSE_STATUS_MESSAGE_TOO_LARGE, nullptr, 0);
        return -1;
    }
    if (len > 0)
        ws.rx_message.append(in, len);

    if (!lws_is_final_fragment(wsi) || lws_remaining_packet_payload(wsi) > 0 || ws.rx_message.empty())
        return 0;

    const std::string message = std::exchange(ws.rx_message, {});
    bool handled = true;
    if (lws_frame_is_binary(wsi))
    {
        if (owner->on_ws_binary)
            handled = run_hook(wsi, [&] { owner->on_ws_binary(ArrByteView(message.data(), message.size())); });
    }
    else if (owner->on_ws_text)
        handled = run_hook(wsi, [&] { owner->on_ws_text(message); });

    return handled ? 0 : -1;
}

Result<Navigator::Impl::WsProxy> Navigator::Impl::ws_proxy()
{
    if (proxy.disabled)
        return WsProxy {};

    auto selected = select_proxy();
    if (!selected.has_value())
        return WsProxy {};

    const auto & [pu, pt] = *selected;
    if (pt != ProxyType::Http)
        return std::unexpected(Error(ErrorCode::not_supported, "Navigator: WebSocket only supports an HTTP proxy"));

    std::string host = pu;
    // lws only speaks clear HTTP to a proxy: its password would leave unencrypted
    if (str::to_lower_copy(host).starts_with("https://"))
        return std::unexpected(Error(ErrorCode::not_supported, "Navigator: WebSocket only supports an HTTP proxy"));
    if (str::to_lower_copy(host).starts_with("http://"))
        host.erase(0, 7);

    // the port goes apart: lws 4.5.8 keeps it in the address it resolves
    WsProxy ws_proxy;
    const size_t port_start = host.find(':', host.starts_with('[') ? host.find(']') : 0);
    if (port_start != std::string::npos)
    {
        ws_proxy.port = str::convert_from_string<unsigned int>(host.substr(port_start + 1)).value_or(0);
        host.erase(port_start);
    }
    if (!proxy.user.empty() && !proxy.pass.empty())
        host = proxy.user + ":" + proxy.pass + "@" + host;
    ws_proxy.address = std::move(host);
    return ws_proxy;
}

Result<Navigator::Impl::WsTarget> Navigator::Impl::ws_target(std::string_view url, ZStringView protocol)
{
    // lws writes the path and the host into the upgrade request as they are
    if (std::ranges::any_of(url, [](char c) { return static_cast<unsigned char>(c) <= 0x20 || c == 0x7f; }))
        return std::unexpected(
            Error(ErrorCode::invalid_argument, "Navigator: space or control character in the WebSocket URL"));
    if (std::ranges::any_of(protocol.view(), [](char c) { return c == '\r' || c == '\n'; }))
        return std::unexpected(Error(ErrorCode::invalid_argument, "Navigator: line break in the WebSocket protocol"));

    Url parsed;
    auto decoded = parsed.decode(url);
    SIHD_UNEXPECTED_RETURN(decoded);
    str::to_lower(parsed.scheme);
    if (parsed.scheme != "ws" && parsed.scheme != "wss" && parsed.scheme != "http" && parsed.scheme != "https")
    {
        return std::unexpected(Error(ErrorCode::invalid_argument,
                                     "Navigator: unsupported WebSocket URL scheme: {}",
                                     sihd::curl::redact_url(url)));
    }

    WsTarget target;
    target.protocol = protocol.view();
    target.host = parsed.host;
    target.address = parsed.host;
    target.port = parsed.port != 0 ? parsed.port : scheme_port(parsed.scheme);
    if (ssrf_guard)
    {
        auto vetted = sihd::net::ip::public_addresses(parsed.host);
        if (!vetted)
        {
            return std::unexpected(Error(ErrorCode::permission_denied,
                                         "SSRF guard blocked a WebSocket connection to a private host: {}",
                                         sihd::curl::redact_url(url)));
        }
        // lws would resolve the name again: the vetted address closes the rebinding window
        target.address = vetted->front();
    }

    // the parsed path has lost the query: keep the raw one, a fragment never reaches the server
    target.path = parsed.path.empty() ? "/" : parsed.path;
    const std::string_view without_fragment = url.substr(0, url.find('#'));
    if (const size_t query_start = without_fragment.find('?'); query_start != std::string_view::npos)
        target.path += without_fragment.substr(query_start);

    if (scheme_is_ssl(parsed.scheme))
    {
        target.ssl_flags = LCCSCF_USE_SSL;
        if (!options.ssl_verify_peer)
            target.ssl_flags |= LCCSCF_ALLOW_SELFSIGNED | LCCSCF_SKIP_SERVER_CERT_HOSTNAME_CHECK;
    }

    // Apply Navigator proxy config: lws otherwise silently uses the http_proxy env var.
    // A non-null http_proxy_address disables that env-var fallback ("" means no proxy).
    auto selected_proxy = this->ws_proxy();
    SIHD_UNEXPECTED_RETURN(selected_proxy);
    if (proxy.disabled || !selected_proxy->address.empty())
    {
        target.proxy_address = std::move(selected_proxy->address);
        target.proxy_port = selected_proxy->port;
    }
    return target;
}

Result<void> Navigator::Impl::ws_open_context(WsTarget && target)
{
    ws.target = std::move(target);

    struct lws_protocols protocols[] = {
        {ws.target.protocol.c_str(), ws_lws_callback, 0, 4096, 0, this, 0},
        LWS_PROTOCOL_LIST_TERM,
    };

    struct lws_context_creation_info ctx_info;
    memset(&ctx_info, 0, sizeof(ctx_info));
    ctx_info.port = CONTEXT_PORT_NO_LISTEN;
    ctx_info.protocols = protocols;
    ctx_info.gid = -1;
    ctx_info.uid = -1;
    ctx_info.user = this;
    if (ws.target.ssl_flags != 0)
        enable_lws_tls(ctx_info);
    if (ws.target.proxy_address)
    {
        ctx_info.http_proxy_address = ws.target.proxy_address->c_str();
        ctx_info.http_proxy_port = ws.target.proxy_port;
    }

    std::unique_ptr<struct lws_context, WsState::LwsContextFree> context(lws_create_context(&ctx_info));
    if (context == nullptr)
        return std::unexpected(
            Error(ErrorCode::unknown, "Navigator: failed to create lws context for WebSocket client"));

    struct lws_client_connect_info connect_info;
    memset(&connect_info, 0, sizeof(connect_info));
    connect_info.context = context.get();
    connect_info.address = ws.target.address.c_str();
    connect_info.port = ws.target.port;
    connect_info.path = ws.target.path.c_str();
    connect_info.host = ws.target.host.c_str();
    connect_info.origin = ws.target.host.c_str();
    connect_info.protocol = ws.target.protocol.c_str();
    connect_info.userdata = this;
    connect_info.ietf_version_or_minus_one = -1;
    connect_info.ssl_connection = ws.target.ssl_flags;

    // lws may report a connection error from within the connect call
    {
        auto lock = ws.waitable.guard();
        ws.context = std::move(context);
        ws.wsi = nullptr;
        ws.connected = false;
        ws.handshake_done = false;
        ws.ended = false;
        ws.close_requested = false;
        ws.close_status = LWS_CLOSE_STATUS_NORMAL;
        ws.connect_error.clear();
        ws.rx_message.clear();
        // the unsent messages belong to the previous connection
        ws.send_queue = {};
    }

    if (lws_client_connect_via_info(&connect_info) == nullptr)
    {
        std::string reason;
        {
            auto lock = ws.waitable.guard();
            reason = ws.connect_error;
        }
        this->ws_close_context();
        return std::unexpected(Error(ErrorCode::io_error,
                                     "Navigator: failed to initiate WebSocket connection{}{}",
                                     reason.empty() ? "" : ": ",
                                     reason));
    }
    return {};
}

void Navigator::Impl::ws_close_context()
{
    std::unique_ptr<struct lws_context, WsState::LwsContextFree> context;
    {
        auto lock = ws.waitable.guard();
        context = std::move(ws.context);
        ws.wsi = nullptr;
    }
    // destroyed out of the lock: lws calls back from there
}

void Navigator::Impl::ws_run()
{
    while (!ws.stop_requested && ws.worker.is_worker_started())
    {
        lws_service(ws.context.get(), 0);

        std::optional<WsTarget> next;
        {
            auto lock = ws.waitable.guard();
            if (!ws.ended)
                continue;
            next = std::exchange(ws.pending, std::nullopt);
        }
        if (!next)
            return;

        this->ws_close_context();
        if (ws.stop_requested)
            return;
        if (auto opened = this->ws_open_context(std::move(*next)); !opened)
        {
            SIHD_LOG(warning, "Navigator: WebSocket reconnection failed: {}", opened.error().message);
            return;
        }
    }
}

bool Navigator::Impl::ws_in_callback() const
{
    return ws.callback_thread == std::this_thread::get_id();
}

Result<void> Navigator::Impl::ws_do_connect(std::string_view url, ZStringView protocol)
{
    auto target = this->ws_target(url, protocol);
    SIHD_UNEXPECTED_RETURN(target);

    if (this->ws_in_callback())
    {
        auto lock = ws.waitable.guard();
        if (ws.stop_requested)
            return std::unexpected(Error(ErrorCode::interrupted, "Navigator: WebSocket is being closed"));
        ws.pending = std::move(*target);
        ws.close_requested = true;
        ws.connected = false;
        return {};
    }

    // the service thread still runs the current context: a new connection replaces it
    this->ws_disconnect();

    size_t established_before = 0;
    {
        auto lock = ws.waitable.guard();
        established_before = ws.established_count;
    }

    auto opened = this->ws_open_context(std::move(*target));
    SIHD_UNEXPECTED_RETURN(opened);

    ws.worker.set_method([this] {
        this->ws_run();
        return true;
    });
    ws.worker.start_worker("navigator-ws");

    ws.waitable.wait_for(options.timeout, [this, established_before] {
        return ws.handshake_done || ws.established_count != established_before;
    });

    std::string reason;
    {
        auto lock = ws.waitable.guard();
        // a callback may already have closed it
        if (ws.established_count != established_before)
            return {};
        reason = ws.connect_error.empty() ? "handshake did not complete" : ws.connect_error;
    }
    this->ws_disconnect();
    return std::unexpected(Error(ErrorCode::io_error, "Navigator: WebSocket connection failed: {}", reason));
}

void Navigator::Impl::ws_disconnect()
{
    // from a callback: the service thread ends the connection, the next call frees it
    if (this->ws_in_callback())
    {
        auto lock = ws.waitable.guard();
        ws.pending.reset();
        ws.close_requested = true;
        ws.connected = false;
        ws.send_queue = {};
        return;
    }

    ws.stop_requested = true;
    {
        auto lock = ws.waitable.guard();
        if (ws.context != nullptr)
            lws_cancel_service(ws.context.get());
    }
    ws.worker.stop_worker();
    this->ws_close_context();

    auto lock = ws.waitable.guard();
    ws.pending.reset();
    ws.connected = false;
    ws.handshake_done = false;
    ws.stop_requested = false;
    // the unsent messages belong to the closed connection
    ws.send_queue = {};
}

bool Navigator::Impl::ws_queue_message(const void *data, size_t len, bool binary)
{
    auto lock = ws.waitable.guard();
    if (!ws.connected || ws.context == nullptr)
        return false;

    WsState::Message msg;
    msg.data.assign(static_cast<const uint8_t *>(data), static_cast<const uint8_t *>(data) + len);
    msg.binary = binary;
    ws.send_queue.push(std::move(msg));

    // lws is not thread safe, only this call is: the service thread asks for the write
    lws_cancel_service(ws.context.get());

    return true;
}

} // namespace sihd::http
