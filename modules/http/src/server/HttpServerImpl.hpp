#ifndef __SIHD_HTTP_SRC_SERVER_HTTPSERVERIMPL_HPP__
#define __SIHD_HTTP_SRC_SERVER_HTTPSERVERIMPL_HPP__

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <sihd/http/AWebsocketHandler.hpp>
#include <sihd/http/HttpRequest.hpp>
#include <sihd/http/HttpResponse.hpp>
#include <sihd/http/HttpServer.hpp>
#include <sihd/http/HttpStatus.hpp>
#include <sihd/http/IHttpAuthenticator.hpp>
#include <sihd/http/IHttpFilter.hpp>
#include <sihd/http/MimeTypes.hpp>
#include <sihd/http/WebService.hpp>
#include <sihd/util/Array.hpp>
#include <sihd/util/str.hpp>

#include "../WriteProtocol.hpp"
#include "../lws.hpp"
#include "WebsocketConnection.hpp"

#ifndef SIHD_HTTP_URI_BUFSIZE
# define SIHD_HTTP_URI_BUFSIZE 512
#endif

#ifndef SIHD_HTTP_HEADER_VALUE_BUFSIZE
# define SIHD_HTTP_HEADER_VALUE_BUFSIZE 2048
#endif

#ifndef SIHD_HTTP_HEADERS_BUFSIZE
# define SIHD_HTTP_HEADERS_BUFSIZE (LWS_PRE + LWS_RECOMMENDED_MIN_HEADER_SPACE)
#endif

namespace sihd::http
{

struct HttpServer::Impl
{
        struct HttpSession
        {
                void new_request();

                struct lws *wsi = nullptr;
                void *in = nullptr;
                size_t len = 0;
                int rc = 0;
                HttpRequest::RequestType request_type = HttpRequest::None;
                sihd::util::ArrChar content;
                size_t content_length = 0;
                size_t content_size = 0;
                std::unique_ptr<IBodyStream> body_stream;
                std::unique_ptr<HttpRequest> request;
                HttpResponse::StreamProvider stream_provider;
                size_t stream_sent = 0;
                size_t stream_length = 0;
                std::optional<std::string> cached_auth_header;
                // lws expects the request body, the transaction cannot end yet
                bool waiting_body = false;
                // the response writes past this callback: a stream or a served file
                bool response_pending = false;
                bool reject_body = false;
                bool close_after_stream = false;
                // one way: a body the server refused leaves the connection unusable, the
                // response is flushed and the connection closed instead of desyncing it
                bool close_connection = false;

                static constexpr size_t max_retained_body_capacity = 64 * 1024;
        };

        // lws keeps a pointer to it in its zeroed session memory, from the upgrade checks until the close
        struct WebsocketSession
        {
                std::unique_ptr<WebsocketConnection> connection;
                std::unique_ptr<AWebsocketHandler> handler;
                bool opened = false;
        };

        Impl(HttpServer *server);
        ~Impl();

        void session_init(HttpSession *session);
        void session_cleanup(HttpSession *session);

        static int _global_http_lws_callback(struct lws *wsi,
                                             enum lws_callback_reasons reason,
                                             void *user,
                                             void *in,
                                             size_t len);
        static int _global_websocket_lws_callback(struct lws *wsi,
                                                  enum lws_callback_reasons reason,
                                                  void *user,
                                                  void *in,
                                                  size_t len);

        int _lws_http_callback(struct lws *wsi, enum lws_callback_reasons reason, void *user, void *in, size_t len);
        HttpRequest::RequestType get_request_type(struct lws *wsi);
        bool is_cors_preflight(struct lws *wsi);
        int on_http_request(HttpSession *session, const std::string & path);
        int on_http_body(HttpSession *session, const uint8_t *buf, size_t size);
        int on_http_body_end(HttpSession *session);
        // ends the lws transaction, or drops the connection when the body was refused
        int complete_transaction(HttpSession *session, int rc);
        bool check_stream_length(HttpSession *session);
        WebService *_get_webservice_from_path(std::string_view path, std::string *webservice_name = nullptr);
        bool check_webservices(HttpSession *session, const std::string & path);
        // returns the announced body length, or nothing once the body was refused
        std::optional<size_t>
            resolve_body_length(HttpSession *session, HttpRequest & request, const std::string & webservice_name);
        // installs the body stream, false once the body was refused
        bool prepare_body_stream(HttpSession *session,
                                 WebService *webservice,
                                 HttpRequest & request,
                                 size_t content_length,
                                 const std::string & webservice_name);
        bool serve_bodyless(HttpSession *session, WebService *webservice, HttpRequest & request);
        int serve_body(HttpSession *session);
        // fills the request fields the stream providers and handlers may read while the body streams in
        void populate_request(struct lws *wsi, HttpRequest & request);
        // answers a request no route matched, from either the bodyless or the body path
        bool serve_not_found(HttpSession *session, std::string_view path);

        struct AuthResult
        {
                bool authorized = false;
                std::string user;
                std::string token;
        };

        static std::unordered_map<std::string, std::string>
            parse_query_params(const std::vector<std::string> & uri_args);
        // no web service: the authenticator of the server
        bool check_and_apply_auth(HttpSession *session, WebService *webservice, HttpRequest & request);
        bool check_resource_auth(HttpSession *session, const std::string & path, bool found);
        bool send_response(HttpSession *session, HttpResponse & response);
        bool serve_webservice(HttpSession *session, WebService *webservice, HttpRequest & request);
        AuthResult parse_authorization(std::string_view auth_header_value, IHttpAuthenticator *authenticator);
        IHttpAuthenticator *get_authenticator_for(WebService *webservice);

        bool has_oversized_header(struct lws *wsi);
        std::optional<std::string> get_header(struct lws *wsi, enum lws_token_indexes idx);
        // name must carry its trailing ':' as lws matches it verbatim
        std::optional<std::string> get_custom_header(struct lws *wsi, std::string_view name);
        void apply_request_headers(struct lws *wsi, HttpRequest & request);
        std::string get_client_ip(struct lws *wsi);
        std::vector<std::string> get_uri_args(struct lws *wsi);
        bool send_404(HttpSession *session, std::string_view html_404);
        bool write_body(HttpSession *session, std::string_view body);
        // header-only error response, allow is the method list of a 405
        bool send_http_error(HttpSession *session, int code, const std::string & allow = {});
        // refuses the body: the response carries connection: close and the transaction
        // ends by dropping the connection instead of desyncing it
        bool reject_body(HttpSession *session, int code);
        bool reject_body(HttpSession *session, HttpResponse & response);
        void mark_body_rejected(HttpSession *session);
        bool send_http_redirect(struct lws *wsi, const std::string & redirect_path, int code = 301);
        bool send_http_headers(struct lws *wsi, HttpResponse & response);

        int _lws_websocket_callback(struct lws *wsi,
                                    enum lws_callback_reasons reason,
                                    void *user,
                                    void *in,
                                    size_t len);
        // false refuses the upgrade, true leaves the session in the slot
        bool open_websocket_session(struct lws *wsi, WebsocketSession **slot);
        void close_websocket_session(WebsocketSession **slot);
        int receive_websocket_message(struct lws *wsi, WebsocketSession & session, const char *in, size_t len);
        int on_websocket_write(struct lws *wsi, WebsocketConnection & connection);
        bool write_websocket_frame(struct lws *wsi, std::string_view data, WriteProtocol protocol);

        enum class MessagePiece
        {
            partial,
            complete,
            too_large,
        };
        // lws hands a message over in rx buffer sized pieces and per fragment: the handler reads it whole
        MessagePiece gather_websocket_message(struct lws *wsi, const char *in, size_t len, std::string & message);
        std::optional<HttpRequest> make_upgrade_request(struct lws *wsi);
        // an upgrade skips the http callbacks: the checks of a plain request are redone here
        bool allow_websocket_upgrade(struct lws *wsi, HttpRequest & request);
        bool is_websocket_origin_allowed(struct lws *wsi);
        bool pass_http_filter(struct lws *wsi, std::string_view uri);

        bool add_protocol(const char *name, lws_callback_function *callback, size_t struct_size, size_t tx_packet_size);
        void wake_websockets(int service_thread_index);

        HttpServer *server;

        std::atomic<bool> stop;
        int port;
        std::atomic<int> listen_port {0};
        std::string root_dir;
        std::set<std::string> resources_path;
        std::string ssl_cert_path;
        std::string ssl_cert_key;
        std::mutex mutex;

        lws_http_mount *lws_mount_ptr;
        lws_context *lws_context_ptr;
        size_t protocols_count;
        lws_protocols *lws_protocols_ptr;

        std::vector<WebsocketFactory> websocket_factories;
        std::set<std::string> websocket_origins;
        IHttpFilter *http_filter;
        IHttpAuthenticator *http_authenticator;
        std::string encoding;
        std::string default_server_name;
        std::string default_cors_origin;
        std::string iface = "127.0.0.1";

        std::string page_404_path;

        size_t max_request_size = 1024 * 1024 * 1024;
        bool resources_authenticated = true;
        size_t max_message_size = 1024 * 1024;
        size_t websocket_max_pending = 1024;
        std::mutex websocket_messages_mutex;
        std::map<struct lws *, std::string> websocket_messages;
        // a buffered body is read fully in memory: streaming is the path for bigger payloads
        size_t max_buffered_request_size = 16 * 1024 * 1024;

        MimeTypes mime;

        size_t service_thread_count = 1;
        std::vector<std::thread> service_threads;
        // lws lets a thread touch its own connections only: each one reads and writes its set
        std::vector<std::unordered_set<struct lws *>> websockets_by_thread;

        std::mutex sessions_mutex;
        std::unordered_set<HttpSession *> active_sessions;
};

} // namespace sihd::http

#endif
