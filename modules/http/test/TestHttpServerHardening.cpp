#include <algorithm>
#include <array>

#include <gtest/gtest.h>

#include <sihd/crypto/Certificate.hpp>
#include <sihd/crypto/PrivateKey.hpp>
#include <sihd/http/HttpStatus.hpp>
#include <sihd/http/request.hpp>
#include <sihd/net/IpAddr.hpp>
#include <sihd/net/Socket.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/ALogger.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>

#include "http_test_helpers.hpp"
#include <openssl/ssl.h>

namespace test
{

using namespace sihd::http;
using namespace sihd::util;
using namespace sihd::sys;

class TestHttpServerHardening: public ::testing::Test
{
    protected:
        TestHttpServerHardening() { LoggerManager::stream(); }
        virtual ~TestHttpServerHardening() { LoggerManager::clear_loggers(); }
};

struct TlsServerScope: ServerScope
{
        TmpDir tmp_dir;

        TlsServerScope()
        {
            const std::string cert_path = fs::combine(tmp_dir.path(), "cert.pem");
            const std::string key_path = fs::combine(tmp_dir.path(), "key.pem");
            sihd::crypto::PrivateKey key;
            sihd::crypto::Certificate certificate;
            EXPECT_TRUE(key.generate_rsa(2048).has_value());
            EXPECT_TRUE(certificate.generate_self_signed(key, "localhost").has_value());
            EXPECT_TRUE(key.save_pem(key_path).has_value());
            EXPECT_TRUE(certificate.save_pem(cert_path).has_value());
            EXPECT_TRUE(server.set_ssl_cert_path(cert_path));
            EXPECT_TRUE(server.set_ssl_cert_key(key_path));

            server._webservice->set_entry_point("hello", [](const HttpRequest &, HttpResponse & resp) {
                resp.set_plain_content("hello");
            });
            server._webservice->set_entry_point(
                "echo",
                [](const HttpRequest & req, HttpResponse & resp) { resp.set_plain_content(req.content().cpp_str()); },
                HttpRequest::Post);
        }

        static RequestOptions self_signed_options()
        {
            RequestOptions options;
            options.ssl_verify_peer = false;
            options.ssl_verify_host = false;
            return options;
        }
};

namespace
{

struct SslDelete
{
        void operator()(SSL_CTX *context) const { SSL_CTX_free(context); }
        void operator()(SSL *ssl) const { SSL_free(ssl); }
};

std::string negotiated_protocol(int port)
{
    // ALPN list: each name after its length, "h2" preferred then "http/1.1"
    constexpr std::array<unsigned char, 12> offered = {2, 'h', '2', 8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
    sihd::net::Socket socket("ipv4", "stream", "tcp");
    if (!socket.connect(sihd::net::IpAddr("127.0.0.1", port)).has_value())
        return "<not connected>";

    std::unique_ptr<SSL_CTX, SslDelete> context(SSL_CTX_new(TLS_client_method()));
    std::unique_ptr<SSL, SslDelete> ssl(SSL_new(context.get()));
    SSL_set_alpn_protos(ssl.get(), offered.data(), offered.size());
    SSL_set_fd(ssl.get(), socket.socket());
    if (SSL_connect(ssl.get()) != 1)
        return "<handshake failed>";

    const unsigned char *selected = nullptr;
    unsigned int selected_size = 0;
    SSL_get0_alpn_selected(ssl.get(), &selected, &selected_size);
    return selected == nullptr ? "" : std::string(reinterpret_cast<const char *>(selected), selected_size);
}

} // namespace

class RawEscapeDetector: public ALogger
{
    public:
        RawEscapeDetector(std::atomic<bool> & seen): ALogger("raw-escape-detector"), _seen(seen) {}

        void log(const LogInfo &, std::string_view msg) override
        {
            if (std::ranges::contains(msg, '\x1b'))
                _seen = true;
        }

    private:
        std::atomic<bool> & _seen;
};

TEST_F(TestHttpServerHardening, test_tls_server_serves_requests)
{
    TlsServerScope scope;
    scope.start();

    const auto got = sihd::http::get(loopback_url("https://localhost:3001/api/hello"), scope.self_signed_options());
    const auto posted = sihd::http::post(loopback_url("https://localhost:3001/api/echo"),
                                         "body",
                                         scope.self_signed_options());
    const auto missing = sihd::http::get(loopback_url("https://localhost:3001/missing"), scope.self_signed_options());

    ASSERT_TRUE(got.has_value()) << got.error().message;
    EXPECT_EQ(got->status(), HttpStatus::Ok);
    EXPECT_EQ(got->content().cpp_str(), "hello");
    ASSERT_TRUE(posted.has_value()) << posted.error().message;
    EXPECT_EQ(posted->content().cpp_str(), "body");
    ASSERT_TRUE(missing.has_value()) << missing.error().message;
    EXPECT_EQ(missing->status(), HttpStatus::NotFound);
}

TEST_F(TestHttpServerHardening, test_tls_server_applies_the_connection_filter)
{
    TestFilter filter;
    filter.blocked_uri = "/api/echo";
    TlsServerScope scope;
    scope.server.set_http_filter(&filter);
    scope.start();

    const auto posted = sihd::http::post(loopback_url("https://localhost:3001/api/echo"),
                                         "body",
                                         scope.self_signed_options());

    EXPECT_EQ(filter.filter_calls(), 1);
    EXPECT_NE(posted.has_value() ? posted->status() : HttpStatus::Forbidden, HttpStatus::Ok);
}

TEST_F(TestHttpServerHardening, test_tls_server_only_speaks_http_1)
{
    TlsServerScope scope;
    scope.start();

    EXPECT_EQ(negotiated_protocol(loopback_port(3001)), "http/1.1");
}

TEST_F(TestHttpServerHardening, test_tls_server_stops_and_starts_again)
{
    for (int round = 0; round < 3; ++round)
    {
        TlsServerScope scope;
        scope.start();
        if (round > 0)
        {
            const auto got = sihd::http::get(loopback_url("https://localhost:3001/api/hello"),
                                             scope.self_signed_options());
            EXPECT_TRUE(got.has_value());
        }
        scope.stop();
        EXPECT_FALSE(scope.server.is_running());
    }
}

TEST_F(TestHttpServerHardening, test_static_files_need_the_server_authentication)
{
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    ASSERT_TRUE(fs::write(fs::combine(tmp_dir.path(), "secret.txt"), "secret").has_value());
    TestAuth authenticator;
    ServerScope scope;
    scope.server.set_root_dir(tmp_dir.path());
    scope.server.set_authenticator(&authenticator);
    scope.start();
    RequestOptions allowed;
    allowed.username = authenticator.valid_user;
    allowed.password = authenticator.valid_pass;
    RequestOptions refused = allowed;
    refused.password = "wrong";

    const auto anonymous = sihd::http::get(loopback_url("localhost:3001/secret.txt"));
    const auto wrong_password = sihd::http::get(loopback_url("localhost:3001/secret.txt"), refused);
    const auto authenticated = sihd::http::get(loopback_url("localhost:3001/secret.txt"), allowed);

    ASSERT_TRUE(anonymous.has_value());
    EXPECT_EQ(anonymous->status(), HttpStatus::Unauthorized);
    EXPECT_EQ(anonymous->content().cpp_str(), "");
    ASSERT_TRUE(wrong_password.has_value());
    EXPECT_EQ(wrong_password->status(), HttpStatus::Unauthorized);
    ASSERT_TRUE(authenticated.has_value());
    EXPECT_EQ(authenticated->status(), HttpStatus::Ok);
    EXPECT_EQ(authenticated->content().cpp_str(), "secret");

    const auto missing = sihd::http::get(loopback_url("localhost:3001/missing.txt"));
    ASSERT_TRUE(missing.has_value());
    EXPECT_EQ(missing->status(), HttpStatus::Unauthorized);
}

TEST_F(TestHttpServerHardening, test_static_files_can_stay_public)
{
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    ASSERT_TRUE(fs::write(fs::combine(tmp_dir.path(), "page.txt"), "public").has_value());
    TestAuth authenticator;
    ServerScope scope;
    scope.server.set_root_dir(tmp_dir.path());
    scope.server.set_authenticator(&authenticator);
    scope.server._webservice->set_entry_point("hello", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("hello");
    });
    ASSERT_TRUE(scope.server.set_conf("resources_authenticated", false));
    scope.start();

    const auto page = sihd::http::get(loopback_url("localhost:3001/page.txt"));
    const auto service = sihd::http::get(loopback_url("localhost:3001/api/hello"));

    ASSERT_TRUE(page.has_value());
    EXPECT_EQ(page->status(), HttpStatus::Ok);
    EXPECT_EQ(page->content().cpp_str(), "public");
    ASSERT_TRUE(service.has_value());
    EXPECT_EQ(service->status(), HttpStatus::Unauthorized);
}

TEST_F(TestHttpServerHardening, test_relative_resource_path_stays_in_its_root)
{
    ServerScope scope;
    ASSERT_TRUE(scope.server.add_resource_path("."));

    EXPECT_FALSE(scope.server.get_resource_path("/etc/hostname").has_value());
    EXPECT_FALSE(scope.server.get_resource_path("/../../etc/hostname").has_value());
}

TEST_F(TestHttpServerHardening, test_request_path_is_logged_without_control_characters)
{
    std::atomic<bool> raw_escape_seen = false;
    LoggerManager::add(new RawEscapeDetector(raw_escape_seen));
    ServerScope scope;
    scope.start();

    // %1b%5b2J decodes to the escape sequence that clears a terminal
    const auto resp = sihd::http::get(loopback_url("localhost:3001/x%1b%5b2JFAKE"));

    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::NotFound);
    EXPECT_FALSE(raw_escape_seen);
}

TEST_F(TestHttpServerHardening, test_header_longer_than_the_server_buffer_is_refused)
{
    ServerScope scope;
    scope.server._webservice->set_entry_point("hello", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("hello");
    });
    scope.start();
    RawHttpClient client;
    ASSERT_TRUE(client.connect());

    ASSERT_TRUE(client.send(fmt::format("GET /api/hello HTTP/1.1\r\nHost: localhost\r\nAuthorization: Basic {}\r\n\r\n",
                                        std::string(3000, 'a'))));

    const auto resp = client.read_response();
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), 431U);
}

TEST_F(TestHttpServerHardening, test_cors_is_off_by_default)
{
    ServerScope scope;
    scope.server._webservice->set_entry_point("hello", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("hello");
    });
    scope.start();

    auto resp = sihd::http::get(loopback_url("localhost:3001/api/hello"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->http_header().find("access-control-allow-origin"), "");
}

TEST_F(TestHttpServerHardening, test_half_configured_tls_refuses_to_start)
{
    TmpDir dir;
    const std::string cert_path = fs::combine(dir.path(), "cert.pem");
    ASSERT_TRUE(fs::write(cert_path, "cert").has_value());

    FeatureHttpServer server;
    server.set_port(0);
    ASSERT_TRUE(server.set_ssl_cert_path(cert_path));

    EXPECT_FALSE(server.start());
}

TEST_F(TestHttpServerHardening, test_static_serving_stays_in_its_roots)
{
    TmpDir dir;
    const std::string root = fs::combine(dir.path(), "root");
    ASSERT_TRUE(fs::make_directory(root).has_value());
    ASSERT_TRUE(fs::write(fs::combine(root, "plain.txt"), "plain").has_value());
    ASSERT_TRUE(fs::write(fs::combine(dir.path(), "secret.txt"), "secret").has_value());

    if constexpr (build::is_windows == false)
    {
        ASSERT_TRUE(fs::write(fs::combine(root, "odd\\name.txt"), "odd").has_value());
        ASSERT_TRUE(
            fs::make_file_link(fs::combine(dir.path(), "secret.txt"), fs::combine(root, "link.txt")).has_value());
    }

    FeatureHttpServer served_from_root;
    ASSERT_TRUE(served_from_root.set_root_dir(root));
    FeatureHttpServer served_from_resources;
    ASSERT_TRUE(served_from_resources.add_resource_path(root));

    for (FeatureHttpServer *server : {&served_from_root, &served_from_resources})
    {
        EXPECT_TRUE(server->get_resource_path("/plain.txt").has_value());
        EXPECT_FALSE(server->get_resource_path("/../secret.txt").has_value());
        EXPECT_FALSE(server->get_resource_path("/..\\secret.txt").has_value());
        EXPECT_FALSE(server->get_resource_path("/link.txt").has_value());
        EXPECT_EQ(server->get_resource_path("/odd\\name.txt").has_value(), build::is_windows == false);
    }
}

TEST_F(TestHttpServerHardening, test_routing_path_is_decoded_once)
{
    ServerScope scope;
    TestFilter filter;
    filter.blocked_uri = "/api/secret";

    scope.server.set_http_filter(&filter);
    scope.server._webservice->set_entry_point("files/{path...}", [](const HttpRequest & req, HttpResponse & resp) {
        resp.set_plain_content(std::string(req.path_param("path").value_or("")));
    });
    scope.server._webservice->set_entry_point("secret", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("hidden");
    });

    scope.start();

    auto encoded = sihd::http::get(loopback_url("localhost:3001/api/files/%252e%252e%252fetc%252fpasswd"));
    ASSERT_TRUE(encoded.has_value());
    EXPECT_EQ(encoded->status(), HttpStatus::Ok);
    EXPECT_EQ(encoded->content().cpp_str(), "%2e%2e%2fetc%2fpasswd");

    auto single = sihd::http::get(loopback_url("localhost:3001/api/files/a%20b"));
    ASSERT_TRUE(single.has_value());
    EXPECT_EQ(single->content().cpp_str(), "a b");

    auto double_encoded = sihd::http::get(loopback_url("localhost:3001/api/%2573ecret"));
    ASSERT_TRUE(double_encoded.has_value());
    EXPECT_EQ(double_encoded->status(), HttpStatus::NotFound);
}

TEST_F(TestHttpServerHardening, test_slow_client_does_not_block_another_one_and_is_cut)
{
    ServerScope scope;
    scope.server._webservice->set_entry_point("ping", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("pong");
    });
    scope.start();
    constexpr std::string_view head = "GET /api/ping HTTP/1.1\r\nHost: localhost\r\n";

    RawHttpClient slow;
    ASSERT_TRUE(slow.connect());
    // one byte per segment, the empty line ending the headers never comes
    for (const char & byte : head)
        ASSERT_TRUE(slow.send(std::string_view(&byte, 1)));

    RawHttpClient other;
    ASSERT_TRUE(other.connect());
    ASSERT_TRUE(other.send(std::string(head) + "\r\n"));
    auto pong = other.read_response();
    ASSERT_TRUE(pong.has_value());
    EXPECT_EQ(pong->content().cpp_str(), "pong");

    // libwebsockets drops a connection holding incomplete headers after some seconds
    EXPECT_FALSE(slow.still_open_after(40000));
}

TEST_F(TestHttpServerHardening, test_announced_body_is_not_allocated_up_front)
{
    if constexpr (build::is_run_with_sanitizer)
        GTEST_SKIP_("sanitizer allocators make the RSS delta meaningless");

    ServerScope scope;

    scope.server._webservice->set_entry_point(
        "sink",
        [](const HttpRequest &, HttpResponse & resp) { resp.set_plain_content("ok"); },
        HttpRequest::Post);
    scope.server._webservice->set_entry_point("ping", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("pong");
    });
    scope.start();

    constexpr size_t client_count = 12;
    constexpr size_t announced_body_size = 16 * 1024 * 1024;
    constexpr ssize_t eager_allocation = client_count * announced_body_size;
    // one sixth of what eager allocation would take: well above the per connection bookkeeping
    constexpr ssize_t allowed_growth = eager_allocation / 6;
    const std::string announcement = fmt::format(
        "POST /api/sink HTTP/1.1\r\nHost: localhost\r\nContent-Length: {}\r\n\r\n",
        announced_body_size);
    const ssize_t rss_before = sihd::sys::os::current_rss();

    std::vector<std::unique_ptr<RawHttpClient>> silent_clients;
    for (size_t i = 0; i < client_count; ++i)
    {
        auto & client = silent_clients.emplace_back(std::make_unique<RawHttpClient>());
        ASSERT_TRUE(client->connect());
        ASSERT_TRUE(client->send(announcement));
    }

    RawHttpClient barrier;
    ASSERT_TRUE(barrier.connect());
    ASSERT_TRUE(barrier.send("GET /api/ping HTTP/1.1\r\nHost: localhost\r\n\r\n"));
    auto pong = barrier.read_response();
    ASSERT_TRUE(pong.has_value());
    EXPECT_EQ(pong->content().cpp_str(), "pong");

    EXPECT_LT(sihd::sys::os::current_rss() - rss_before, allowed_growth);
}

} // namespace test
