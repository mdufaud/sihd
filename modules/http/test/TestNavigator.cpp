#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include <sihd/crypto/PrivateKey.hpp>
#include <sihd/http/AWebsocketHandler.hpp>
#include <sihd/http/HttpServer.hpp>
#include <sihd/http/HttpStatus.hpp>
#include <sihd/http/Navigator.hpp>
#include <sihd/http/WebService.hpp>
#include <sihd/http/navigator/CsrfExtractor.hpp>
#include <sihd/http/navigator/LinkExtractor.hpp>
#include <sihd/http/navigator/RobotsTxt.hpp>
#include <sihd/http/request.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Stopwatch.hpp>
#include <sihd/util/Waitable.hpp>
#include <sihd/util/Worker.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/time.hpp>

#if defined(__SIHD_LINUX__)
# include <sys/resource.h>
# include <unistd.h>
#endif

#include "http_test_helpers.hpp"

namespace test
{

SIHD_NEW_LOGGER("test");

using namespace sihd::http;
using namespace sihd::util;
using namespace sihd::sys;

namespace
{

constexpr size_t big_message_size = 10000;

class BigMessageWebsocket: public AWebsocketHandler
{
    public:
        BigMessageWebsocket(IWebsocketConnection & connection): AWebsocketHandler(connection) {}

        void on_text(std::string_view text) override
        {
            const size_t size = text == "over the client bound" ? 1024 * 1024 + 1 : big_message_size;
            (void)this->send(std::string(size, 'a'));
        }
};

class BigMessageServer: public HttpServer
{
    public:
        BigMessageServer(): HttpServer("big-message-server")
        {
            this->add_websocket<BigMessageWebsocket>("big-message");
        }
};

enum class CallbackAction
{
    Close,
    Throw,
};

void run_ws_callback(CallbackAction action)
{
    BasicServerScope<SimpleHttpServer> scope;
    scope.server.set_root_dir("test/resources/mount_point");
    scope.start(3003);

    Navigator navigator;
    allow_local_targets(navigator);

    bool callback_returns = false;
    Waitable callback_waitable;
    navigator.on_ws_text = [&](std::string_view) {
        if (action == CallbackAction::Close)
            navigator.ws_close();

        {
            auto callback_lock = callback_waitable.guard();
            callback_returns = true;
        }
        callback_waitable.notify_all();

        if (action == CallbackAction::Throw)
            throw std::runtime_error("user hook failure");
    };

    ASSERT_TRUE(navigator.ws_connect(loopback_url("ws://localhost:3003"), "proto-two"));
    ASSERT_TRUE(navigator.ws_send("hello"));
    EXPECT_TRUE(callback_waitable.wait_for(Duration(time::sec(2)), [&] { return callback_returns; }));

    navigator.ws_close();
    EXPECT_FALSE(navigator.ws_is_connected());
}

#if defined(__SIHD_LINUX__)
void exit_after_robots_parse_under_memory_limit()
{
    constexpr int agents_count = 4000;
    constexpr int rules_count = 4000;
    constexpr rlim_t memory_headroom = 256 * 1024 * 1024;

    std::string content;
    for (int agent = 0; agent < agents_count; ++agent)
        content += fmt::format("User-agent: bot{}\n", agent);
    content += "Disallow: /private\n";
    for (int rule = 0; rule < rules_count; ++rule)
        content += fmt::format("Allow: /public{}\n", rule);

    std::ifstream statm("/proc/self/statm");
    rlim_t mapped_pages = 0;
    statm >> mapped_pages;
    const rlim_t limit = mapped_pages * sysconf(_SC_PAGESIZE) + memory_headroom;
    const struct rlimit address_space {limit, limit};
    if (mapped_pages == 0 || setrlimit(RLIMIT_AS, &address_space) != 0)
        std::_Exit(2);

    RobotsTxt robots;
    robots.parse(content);

    const bool first_refused = !robots.is_allowed("bot0", "/private");
    const bool last_refused = !robots.is_allowed(fmt::format("bot{}", agents_count - 1), "/private");
    std::_Exit(first_refused && last_refused ? 0 : 1);
}
#endif

} // namespace

class TestNavigator: public ::testing::Test
{
    protected:
        TestNavigator() { LoggerManager::stream(); }
        virtual ~TestNavigator() { LoggerManager::clear_loggers(); }
        virtual void SetUp() {}
        virtual void TearDown() {}
};

TEST_F(TestNavigator, test_navigator_basic)
{
    ServerScope scope;

    scope.server._webservice->set_entry_point("hello", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("navigator-ok");
    });
    scope.server._webservice->set_entry_point(
        "echo",
        [](const HttpRequest & req, HttpResponse & resp) { resp.set_plain_content(req.content().cpp_str()); },
        HttpRequest::Post);
    scope.server._webservice->set_entry_point(
        "echo_put",
        [](const HttpRequest & req, HttpResponse & resp) { resp.set_plain_content(req.content().cpp_str()); },
        HttpRequest::Put);
    scope.server._webservice->set_entry_point(
        "del_ok",
        [](const HttpRequest &, HttpResponse & resp) {
            resp.set_status(HttpStatus::Ok);
            resp.set_plain_content("deleted");
        },
        HttpRequest::Delete);

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);

    auto resp = navigator.get(loopback_url("localhost:3001/api/hello"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(resp->content().cpp_str(), "navigator-ok");

    resp = navigator.post(loopback_url("localhost:3001/api/echo"), "hello navigator");
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(resp->content().cpp_str(), "hello navigator");

    resp = navigator.put(loopback_url("localhost:3001/api/echo_put"), "put data");
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(resp->content().cpp_str(), "put data");

    resp = navigator.del(loopback_url("localhost:3001/api/del_ok"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(resp->content().cpp_str(), "deleted");
}

TEST_F(TestNavigator, test_navigator_auth)
{
    ServerScope scope;
    TestAuth auth;

    scope.server.set_authenticator(&auth);
    scope.server._webservice->set_entry_point("secure", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("auth-ok");
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);

    auto resp = navigator.get(loopback_url("localhost:3001/api/secure"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Unauthorized);

    navigator.set_basic_auth("admin", "secret");
    resp = navigator.get(loopback_url("localhost:3001/api/secure"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(resp->content().cpp_str(), "auth-ok");

    navigator.set_token_auth("my-secret-token-123");
    resp = navigator.get(loopback_url("localhost:3001/api/secure"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(resp->content().cpp_str(), "auth-ok");

    navigator.clear_auth();
    resp = navigator.get(loopback_url("localhost:3001/api/secure"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Unauthorized);
}

TEST_F(TestNavigator, test_navigator_cookies)
{
    ServerScope scope;

    scope.server._webservice->set_entry_point("set_cookie", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_cookie("session", "abc123");
        resp.set_plain_content("cookie-set");
    });
    scope.server._webservice->set_entry_point("check_cookie", [](const HttpRequest & req, HttpResponse & resp) {
        resp.set_plain_content(req.cookie("session").value_or(""));
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);

    auto resp = navigator.get(loopback_url("localhost:3001/api/set_cookie"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);

    resp = navigator.get(loopback_url("localhost:3001/api/check_cookie"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(resp->content().cpp_str(), "abc123");

    auto jar = navigator.cookies();
    EXPECT_FALSE(jar.empty());
    EXPECT_EQ(jar["session"], "abc123");
}

TEST_F(TestNavigator, test_navigator_cookies_lists_empty_values)
{
    Navigator navigator;
    ASSERT_TRUE(navigator.set_cookie("empty", "", "example.com").has_value());
    ASSERT_TRUE(navigator.set_cookie("full", "1", "example.com").has_value());

    const auto jar = navigator.cookies();

    EXPECT_EQ(jar, (std::map<std::string, std::string> {{"empty", ""}, {"full", "1"}}));
}

TEST_F(TestNavigator, test_navigator_set_cookie_needs_a_domain)
{
    Navigator navigator;

    const auto set = navigator.set_cookie("session", "abc", "");

    ASSERT_FALSE(set.has_value());
    EXPECT_EQ(set.error().code, ErrorCode::invalid_argument);
    EXPECT_EQ(set.error().message, "a navigator cookie needs a domain");
    EXPECT_TRUE(navigator.cookies().empty());
}

TEST_F(TestNavigator, test_navigator_redirect)
{
    ServerScope scope;

    scope.server._webservice->set_entry_point("hop1", redirect_to(HttpStatus::Found, "http://localhost:3001/api/dest"));
    scope.server._webservice->set_entry_point("post_hop",
                                              redirect_to(HttpStatus::Found, "http://localhost:3001/api/dest"),
                                              HttpRequest::Post);
    scope.server._webservice->set_entry_point("dest", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("arrived");
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);

    auto resp = navigator.get(loopback_url("localhost:3001/api/hop1"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(resp->content().cpp_str(), "arrived");
    EXPECT_FALSE(resp->redirect_history().empty());
    EXPECT_EQ(resp->final_url(), loopback_url("http://localhost:3001/api/dest"));
    EXPECT_FALSE(resp->was_method_downgraded());

    resp = navigator.post(loopback_url("localhost:3001/api/post_hop"), "body");
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(resp->content().cpp_str(), "arrived");
    EXPECT_TRUE(resp->was_method_downgraded());
}

TEST_F(TestNavigator, test_navigator_retry)
{
    ServerScope scope;
    std::atomic<int> calls {0};

    scope.server._webservice->set_entry_point("flaky", [&calls](const HttpRequest &, HttpResponse & resp) {
        if (calls.fetch_add(1) < 2)
        {
            resp.set_status(HttpStatus::ServiceUnavailable);
            resp.set_plain_content("not ready");
        }
        else
        {
            resp.set_plain_content("ok");
        }
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);
    navigator.set_retry(3, 1);

    auto resp = navigator.get(loopback_url("localhost:3001/api/flaky"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(resp->content().cpp_str(), "ok");
    EXPECT_EQ(calls.load(), 3);
}

TEST_F(TestNavigator, test_navigator_retry_after_capped_by_max_wait)
{
    ServerScope scope;
    std::atomic<int> calls {0};

    scope.server._webservice->set_entry_point("limited", [&calls](const HttpRequest &, HttpResponse & resp) {
        if (calls.fetch_add(1) < 1)
        {
            resp.set_status(HttpStatus::TooManyRequests);
            resp.http_header().set_header("retry-after", "3600");
            resp.set_plain_content("slow down");
        }
        else
        {
            resp.set_plain_content("ok");
        }
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);
    navigator.set_retry(1, 1, 20);

    Stopwatch stopwatch;
    auto resp = navigator.get(loopback_url("localhost:3001/api/limited"));
    const Duration elapsed = stopwatch.time();

    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->content().cpp_str(), "ok");
    EXPECT_EQ(calls.load(), 2);
    EXPECT_LT(elapsed, Duration(time::sec(5)));
}

TEST_F(TestNavigator, test_navigator_max_response_size)
{
    ServerScope scope;

    scope.server._webservice->set_entry_point("big", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content(std::string(4096, 'X'));
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);
    navigator.set_max_response_size(64);

    auto resp = navigator.get(loopback_url("localhost:3001/api/big"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_LT(resp->content().size(), 4096u);
    EXPECT_TRUE(resp->truncated());

    navigator.set_max_response_size(0);
    auto whole = navigator.get(loopback_url("localhost:3001/api/big"));
    ASSERT_TRUE(whole.has_value());
    EXPECT_EQ(whole->content().size(), 4096u);
    EXPECT_FALSE(whole->truncated());
}

TEST_F(TestNavigator, test_csrf_extractor)
{
    const std::string html = R"(
<html><body>
<form method="post" action="/login">
  <input type="text" name="username" />
  <input type="hidden" name="_csrf" value="tok3n-abc-XYZ" />
  <button>Login</button>
</form>
</body></html>
)";

    CsrfResult detected = csrf_extract_from_html(html);
    EXPECT_EQ(detected.field_name, "_csrf");
    EXPECT_EQ(detected.value, "tok3n-abc-XYZ");

    CsrfResult named = csrf_extract_from_html(html, std::string_view("_csrf"));
    EXPECT_EQ(named.value, "tok3n-abc-XYZ");

    CsrfResult unknown = csrf_extract_from_html(html, std::string_view("no_such_field"));
    EXPECT_TRUE(unknown.value.empty());
}

TEST_F(TestNavigator, test_robots_txt)
{
    const std::string_view content = R"(
User-agent: *
Disallow: /private/
Disallow: /admin/
Allow: /admin/public/
Crawl-delay: 2

User-agent: Googlebot
Allow: /
)";

    RobotsTxt robots;
    robots.parse(content);

    EXPECT_TRUE(robots.is_allowed("anybot", "/index.html"));
    EXPECT_FALSE(robots.is_allowed("anybot", "/private/secret"));
    EXPECT_FALSE(robots.is_allowed("anybot", "/admin/dashboard"));
    EXPECT_TRUE(robots.is_allowed("anybot", "/admin/public/page"));

    auto delay = robots.crawl_delay("anybot");
    ASSERT_TRUE(delay.has_value());
    EXPECT_EQ(*delay, 2L);

    EXPECT_TRUE(robots.is_allowed("Googlebot", "/anything"));
}

TEST_F(TestNavigator, test_link_extractor)
{
    const std::string html = R"(
<html><body>
<a href="/about" rel="nofollow">About Us</a>
<a href="https://example.com/page">External</a>
<img src="/img/logo.png" alt="Logo" />
<link href="/css/style.css" rel="stylesheet" />
<script src="/js/app.js"></script>
</body></html>
)";

    auto links = extract_links(html, "https://mysite.com");

    ASSERT_EQ(links.size(), 5u);

    EXPECT_EQ(links[0].tag, "a");
    EXPECT_EQ(links[0].url, "https://mysite.com/about");
    EXPECT_EQ(links[0].rel, "nofollow");

    EXPECT_EQ(links[1].tag, "a");
    EXPECT_EQ(links[1].url, "https://example.com/page");

    EXPECT_EQ(links[2].tag, "img");
    EXPECT_EQ(links[2].url, "https://mysite.com/img/logo.png");
    EXPECT_EQ(links[2].text, "Logo");

    EXPECT_EQ(links[3].tag, "link");
    EXPECT_EQ(links[3].url, "https://mysite.com/css/style.css");
    EXPECT_EQ(links[3].rel, "stylesheet");

    EXPECT_EQ(links[4].tag, "script");
    EXPECT_EQ(links[4].url, "https://mysite.com/js/app.js");

    auto no_base = extract_links(html);
    EXPECT_FALSE(no_base.empty());
    EXPECT_EQ(no_base[0].url, "/about");
}

TEST_F(TestNavigator, test_navigator_head)
{
    ServerScope scope;

    scope.server._webservice->set_entry_point("hello", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("should-not-appear-in-head");
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);

    auto resp = navigator.head(loopback_url("localhost:3001/api/hello"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->content().size(), 0u);
}

TEST_F(TestNavigator, test_navigator_redirect_policy_none)
{
    ServerScope scope;

    scope.server._webservice->set_entry_point("redir",
                                              redirect_to(HttpStatus::Found, "http://localhost:3001/api/dest"));
    scope.server._webservice->set_entry_point("dest", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("arrived");
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);
    navigator.set_redirect_policy(RedirectPolicy::None);

    auto resp = navigator.get(loopback_url("localhost:3001/api/redir"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Found);
    EXPECT_TRUE(resp->redirect_history().empty());
}

TEST_F(TestNavigator, test_navigator_meta_refresh)
{
    ServerScope scope;

    // built per request: the server port is published once it started
    const auto meta_page = [] {
        return loopback_url(
            R"(<html><head><meta http-equiv="refresh" content="0; url=http://localhost:3001/api/dest"></head></html>)");
    };
    scope.server._webservice->set_entry_point("meta_html", [&meta_page](const HttpRequest &, HttpResponse & resp) {
        const std::string page = meta_page();
        ASSERT_TRUE(resp.set_content({page.data(), page.size()}).has_value());
        resp.set_content_type("text/html");
    });
    scope.server._webservice->set_entry_point("meta_mixed_case",
                                              [&meta_page](const HttpRequest &, HttpResponse & resp) {
                                                  const std::string page = meta_page();
                                                  ASSERT_TRUE(resp.set_content({page.data(), page.size()}).has_value());
                                                  resp.set_content_type("Text/HTML; charset=UTF-8");
                                              });
    scope.server._webservice->set_entry_point("meta_plain", [&meta_page](const HttpRequest &, HttpResponse & resp) {
        ASSERT_TRUE(resp.set_plain_content(meta_page()));
    });
    scope.server._webservice->set_entry_point("dest", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("arrived");
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);

    auto html = navigator.get(loopback_url("localhost:3001/api/meta_html"));
    ASSERT_TRUE(html.has_value());
    EXPECT_EQ(html->content().cpp_str(), "arrived");
    EXPECT_EQ(html->final_url(), loopback_url("http://localhost:3001/api/dest"));

    auto mixed_case = navigator.get(loopback_url("localhost:3001/api/meta_mixed_case"));
    ASSERT_TRUE(mixed_case.has_value());
    EXPECT_EQ(mixed_case->content().cpp_str(), "arrived");

    auto plain = navigator.get(loopback_url("localhost:3001/api/meta_plain"));
    ASSERT_TRUE(plain.has_value());
    EXPECT_EQ(plain->content().cpp_str(), meta_page());
}

TEST_F(TestNavigator, test_navigator_custom_headers)
{
    ServerScope scope;

    scope.server._webservice->set_entry_point("echo", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("ok");
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);
    navigator.set_header("X-Custom", "test-value");

    auto resp = navigator.get(loopback_url("localhost:3001/api/echo"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);

    navigator.remove_header("X-Custom");
    resp = navigator.get(loopback_url("localhost:3001/api/echo"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);

    navigator.set_header("X-A", "1");
    navigator.set_header("X-B", "2");
    navigator.clear_headers();
    resp = navigator.get(loopback_url("localhost:3001/api/echo"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
}

TEST_F(TestNavigator, test_navigator_user_agent_reaches_the_request)
{
    ServerScope scope;

    std::string seen_agent;
    scope.server._webservice->set_entry_point("echo", [&seen_agent](const HttpRequest & req, HttpResponse & resp) {
        seen_agent = std::string(req.http_header().find("user-agent"));
        resp.set_plain_content("ok");
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);
    navigator.set_user_agent("sihd-navigator/1.0");

    auto resp = navigator.get(loopback_url("localhost:3001/api/echo"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(seen_agent, "sihd-navigator/1.0");
}

TEST_F(TestNavigator, test_navigator_ws_send_receive)
{
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP_("has weird interaction with lws and tsan");

    SimpleHttpServer server;
    server.set_root_dir("test/resources/mount_point");
    server.set_port(0);

    Worker worker([&server] {
        server.start();
        return true;
    });
    ASSERT_TRUE(worker.start_sync_worker("ws-navigator-server"));
    ASSERT_TRUE(server.wait_ready(std::chrono::milliseconds(500)));
    PublishedPort published(3003, server.get_port());

    Navigator navigator;
    allow_local_targets(navigator);

    std::optional<std::string> ws_reply;
    Waitable reply_waitable;

    navigator.on_ws_text = [&](std::string_view msg) {
        auto reply_lock = reply_waitable.guard();
        ws_reply = std::string(msg);
        reply_waitable.notify_all();
    };

    ASSERT_TRUE(navigator.ws_connect(loopback_url("ws://localhost:3003"), "proto-two"));
    ASSERT_TRUE(navigator.ws_send("hello from navigator"));

    reply_waitable.wait_for(Duration(time::sec(2)), [&] { return ws_reply.has_value(); });
    ASSERT_TRUE(ws_reply.has_value());
    EXPECT_EQ(*ws_reply, "hello world");

    navigator.ws_close();

    server.set_service_wait_stop(true);
    server.stop();

    EXPECT_EQ(server._nopen, 1);
    EXPECT_EQ(server._nread, 1);
    EXPECT_EQ(server._nwrite, 1);
    EXPECT_GE(server._nclosed, 1);
}

TEST_F(TestNavigator, test_navigator_ws_connect_twice_replaces_the_connection)
{
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP_("has weird interaction with lws and tsan");

    BasicServerScope<SimpleHttpServer> scope;
    scope.server.set_root_dir("test/resources/mount_point");
    scope.start(3003);
    Navigator navigator;
    allow_local_targets(navigator);
    std::optional<std::string> ws_reply;
    Waitable reply_waitable;
    navigator.on_ws_text = [&](std::string_view msg) {
        auto reply_lock = reply_waitable.guard();
        ws_reply = std::string(msg);
        reply_waitable.notify_all();
    };

    ASSERT_TRUE(navigator.ws_connect(loopback_url("ws://localhost:3003"), "proto-two"));
    ASSERT_TRUE(navigator.ws_connect(loopback_url("ws://localhost:3003"), "proto-two"));
    ASSERT_TRUE(navigator.ws_send("hello from navigator"));

    reply_waitable.wait_for(Duration(time::sec(2)), [&] { return ws_reply.has_value(); });
    ASSERT_TRUE(ws_reply.has_value());
    EXPECT_EQ(*ws_reply, "hello world");
    navigator.ws_close();
    scope.stop();
    EXPECT_EQ(scope.server._nopen, 2);
    EXPECT_EQ(scope.server._nread, 1);
}

TEST_F(TestNavigator, test_navigator_ws_close_drops_the_send_queue)
{
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP_("has weird interaction with lws and tsan");

    BasicServerScope<SimpleHttpServer> scope;
    scope.server.set_root_dir("test/resources/mount_point");
    scope.start(3003);
    Navigator navigator;
    allow_local_targets(navigator);

    std::optional<std::string> ws_reply;
    Waitable reply_waitable;
    navigator.on_ws_text = [&](std::string_view msg) {
        auto reply_lock = reply_waitable.guard();
        ws_reply = std::string(msg);
        reply_waitable.notify_all();
    };

    SimpleHttpServer & server = scope.server;
    const auto closed = [&server](int count) {
        return server._ws_waitable.wait_for(Duration(time::sec(2)),
                                            [&server, count] { return server._nclosed >= count; });
    };
    const auto reads = [&server] {
        auto lock = server._ws_waitable.guard();
        return server._nread;
    };

    // closed with most of the queue unsent: none of it may reach the next connection
    ASSERT_TRUE(navigator.ws_connect(loopback_url("ws://localhost:3003"), "proto-two"));
    for (int i = 0; i < 3000; ++i)
        ASSERT_TRUE(navigator.ws_send("stale"));
    navigator.ws_close();
    ASSERT_TRUE(closed(1));
    const int stale_reads = reads();
    {
        auto reply_lock = reply_waitable.guard();
        ws_reply.reset();
    }

    ASSERT_TRUE(navigator.ws_connect(loopback_url("ws://localhost:3003"), "proto-two"));
    ASSERT_TRUE(navigator.ws_send("fresh"));
    reply_waitable.wait_for(Duration(time::sec(2)), [&] { return ws_reply.has_value(); });
    navigator.ws_close();
    ASSERT_TRUE(closed(2));

    EXPECT_EQ(reads() - stale_reads, 1);
}

TEST_F(TestNavigator, test_navigator_download)
{
    ServerScope scope;

    const std::string payload = "downloaded-content-1234";

    scope.server._webservice->set_entry_point("file", [&](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content(payload);
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);

    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string path = fs::combine({tmp_dir.path(), "download.txt"});
    auto resp = navigator.download(loopback_url("localhost:3001/api/file"), path);
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(resp->content().size(), 0u);
    EXPECT_EQ(fs::read_all(path), payload);
}

TEST_F(TestNavigator, test_navigator_put_file)
{
    ServerScope scope;
    std::string received;

    scope.server._webservice->set_entry_point(
        "upload",
        [&](const HttpRequest & req, HttpResponse & resp) {
            received = req.content().cpp_str();
            resp.set_plain_content("ok");
        },
        HttpRequest::Put);

    scope.start();

    // larger than one curl read buffer: the file must stream through the read callback
    std::string content(256 * 1024, 'x');
    for (size_t i = 0; i < content.size(); i += 16)
        content.replace(i, 16, "0123456789abcdef");

    sihd::sys::TmpDir dir;
    ASSERT_TRUE(dir);
    const std::string path = sihd::sys::fs::combine(dir.path(), "upload.bin");
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(content.data(), (std::streamsize)content.size());
    }

    Navigator navigator;
    allow_local_targets(navigator);

    auto resp = navigator.put_file(loopback_url("localhost:3001/api/upload"), path);
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(received, content);

    EXPECT_FALSE(navigator.put_file(loopback_url("localhost:3001/api/upload"), "/no/such/file/here").has_value());
}

// one navigator: the transfer handle is reused, connections stay alive
TEST_F(TestNavigator, test_navigator_connection_reuse)
{
    ServerScope scope;
    int get_count = 0;

    scope.server._webservice->set_entry_point("counter", [&get_count](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("hit-" + std::to_string(++get_count));
    });
    scope.server._webservice->set_entry_point(
        "counter",
        [](const HttpRequest & req, HttpResponse & resp) { resp.set_plain_content(req.content().cpp_str()); },
        HttpRequest::Post);

    scope.start(3005);

    Navigator navigator;
    allow_local_targets(navigator);

    for (int i = 1; i <= 3; ++i)
    {
        auto response = navigator.get(loopback_url("localhost:3005/api/counter"));
        ASSERT_TRUE(response.has_value());
        EXPECT_EQ(response->content().cpp_str(), "hit-" + std::to_string(i));
        EXPECT_EQ(navigator.new_connection_count(), i == 1 ? 1 : 0);
    }

    {
        auto response = navigator.post(loopback_url("localhost:3005/api/counter"), "posted");
        ASSERT_TRUE(response.has_value());
        EXPECT_EQ(response->content().cpp_str(), "posted");
        EXPECT_EQ(navigator.new_connection_count(), 0);
    }

    {
        auto response = navigator.get(loopback_url("localhost:3005/api/counter"));
        ASSERT_TRUE(response.has_value());
        EXPECT_EQ(response->content().cpp_str(), "hit-4");
        EXPECT_EQ(navigator.new_connection_count(), 0);
    }
    EXPECT_EQ(get_count, 4);
}

TEST_F(TestNavigator, test_navigator_interceptor_observe)
{
    ServerScope scope;

    scope.server._webservice->set_entry_point("hello", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("intercepted");
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);

    int before_calls = 0;
    int after_calls = 0;
    std::string seen_method;
    int seen_status = 0;

    navigator.on_before_request = [&](RequestInfo & info) {
        before_calls++;
        seen_method = info.method;
        return true;
    };
    navigator.on_after_response = [&](const NavigatorResponse & resp) {
        after_calls++;
        seen_status = resp.status();
    };

    auto resp = navigator.get(loopback_url("localhost:3001/api/hello"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(before_calls, 1);
    EXPECT_EQ(after_calls, 1);
    EXPECT_EQ(seen_method, "GET");
    EXPECT_EQ(seen_status, 200);
}

TEST_F(TestNavigator, test_navigator_interceptor_rewrite)
{
    ServerScope scope;

    std::string seen_content_type;

    scope.server._webservice->set_entry_point(
        "echo",
        [&](const HttpRequest & req, HttpResponse & resp) {
            seen_content_type = std::string(req.http_header().content_type().value_or(""));
            resp.set_plain_content(req.content().cpp_str());
        },
        HttpRequest::Post);

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);

    navigator.on_before_request = [](RequestInfo & info) {
        info.url = loopback_url("localhost:3001/api/echo");
        info.method = "POST";
        info.headers["content-type"] = "application/sihd";
        return true;
    };

    auto resp = navigator.get(loopback_url("localhost:3001/api/unused"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(seen_content_type, "application/sihd");
}

TEST_F(TestNavigator, test_navigator_multipart)
{
    ServerScope scope;

    std::string seen_username;
    std::string seen_bio;

    scope.server._webservice->set_entry_point(
        "upload",
        [&](const HttpRequest & req, HttpResponse & resp) {
            if (const Multipart *multipart = req.multipart(); multipart != nullptr)
            {
                seen_username = multipart->value("username").value_or("");
                seen_bio = multipart->value("bio").value_or("");
            }
            resp.set_plain_content("ok");
        },
        HttpRequest::Post);

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);

    Multipart form;
    form.add_field("username", "testuser");
    form.add_field("bio", "hello world");

    auto resp = navigator.post_multipart(loopback_url("localhost:3001/api/upload"), form);
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);

    EXPECT_EQ(seen_username, "testuser");
    EXPECT_EQ(seen_bio, "hello world");
}

TEST_F(TestNavigator, test_navigator_multipart_file)
{
    ServerScope scope;

    std::string seen_field;
    std::string seen_filename;
    std::string seen_content_type;
    std::string seen_data;

    scope.server._webservice->set_entry_point(
        "upload",
        [&](const HttpRequest & req, HttpResponse & resp) {
            if (const Multipart *multipart = req.multipart(); multipart != nullptr)
            {
                seen_field = multipart->value("description").value_or("");
                if (const Multipart::Part *file = multipart->file("document"); file != nullptr)
                {
                    seen_filename = file->filename;
                    seen_content_type = file->content_type;
                    seen_data = file->data;
                }
            }
            resp.set_plain_content("ok");
        },
        HttpRequest::Post);

    scope.start();

    sihd::sys::TmpDir dir;
    ASSERT_TRUE(dir);
    const std::string path = sihd::sys::fs::combine(dir.path(), "multipart.txt");
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << "file payload";
    }

    Multipart form;
    form.add_field("description", "a file");
    form.add_file("document", path, "document.txt", "text/plain");

    Navigator navigator;
    allow_local_targets(navigator);

    auto resp = navigator.post_multipart(loopback_url("localhost:3001/api/upload"), form);
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::Ok);
    EXPECT_EQ(seen_field, "a file");
    EXPECT_EQ(seen_filename, "document.txt");
    EXPECT_EQ(seen_content_type, "text/plain");
    EXPECT_EQ(seen_data, "file payload");
}

TEST_F(TestNavigator, test_navigator_multipart_malformed)
{
    ServerScope scope;

    int calls = 0;

    scope.server._webservice->set_entry_point(
        "upload",
        [&](const HttpRequest &, HttpResponse & resp) {
            calls++;
            resp.set_plain_content("ok");
        },
        HttpRequest::Post);

    scope.start();

    RequestOptions options;
    options.headers["content-type"] = "multipart/form-data; boundary=boundary";

    auto resp = sihd::http::post(loopback_url("localhost:3001/api/upload"), "not a multipart body", options);
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::BadRequest);
    EXPECT_EQ(calls, 0);
}

TEST_F(TestNavigator, test_navigator_interceptor_cancel)
{
    ServerScope scope;

    scope.server._webservice->set_entry_point("hello", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("should-not-reach");
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);

    navigator.on_before_request = [](RequestInfo &) {
        return false;
    };

    auto resp = navigator.get(loopback_url("localhost:3001/api/hello"));
    ASSERT_FALSE(resp.has_value());
    EXPECT_EQ(resp.error().message, "request cancelled by the on_before_request interceptor");

    navigator.on_before_request = nullptr;
    resp = navigator.get(loopback_url("localhost:3001/api/hello"));
    ASSERT_TRUE(resp.has_value());
}

TEST_F(TestNavigator, test_navigator_error_message)
{
    ServerScope scope;

    scope.server._webservice->set_entry_point("hello", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("navigator-ok");
    });

    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);

    auto resp = navigator.get(loopback_url("localhost:3001/api/hello"));
    ASSERT_TRUE(resp.has_value());

    resp = navigator.get("localhost:19999/api/hello");
    ASSERT_FALSE(resp.has_value());
    EXPECT_FALSE(resp.error().message.empty());

    resp = navigator.get(loopback_url("localhost:3001/api/hello"));
    ASSERT_TRUE(resp.has_value());

    navigator.set_ssrf_guard(true);
    resp = navigator.get(loopback_url("http://127.0.0.1:3001/api/hello"));
    ASSERT_FALSE(resp.has_value());
    EXPECT_EQ(resp.error().message,
              loopback_url("SSRF guard blocked a request to a private host: http://127.0.0.1:3001/api/hello"));

    // curl takes a URL without scheme, the guard must see the host all the same
    resp = navigator.get(loopback_url("127.0.0.1:3001/api/hello"));
    ASSERT_FALSE(resp.has_value());
    EXPECT_EQ(resp.error().message,
              loopback_url("SSRF guard blocked a request to a private host: 127.0.0.1:3001/api/hello"));
}

TEST_F(TestNavigator, test_navigator_ws_proxy_auth)
{
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP_("has weird interaction with lws and tsan");

    SimpleConnectProxy proxy("testuser", "testpass");
    ASSERT_TRUE(proxy.start());
    PublishedPort proxy_port(3099, proxy.port());

    SimpleHttpServer server;
    server.set_root_dir("test/resources/mount_point");
    server.set_port(0);

    Worker worker([&server] {
        server.start();
        return true;
    });
    ASSERT_TRUE(worker.start_sync_worker("ws-proxy-server"));
    ASSERT_TRUE(server.wait_ready(std::chrono::milliseconds(500)));
    PublishedPort published(3013, server.get_port());

    const auto run_ws = [](const std::string & proxy_url, const std::string & user, const std::string & pass) {
        Navigator navigator;
        navigator.set_ssrf_guard(false);
        navigator.set_proxy(loopback_url(proxy_url));
        navigator.set_proxy_auth(user, pass);

        std::optional<std::string> reply;
        Waitable waitable;
        navigator.on_ws_text = [&](std::string_view msg) {
            auto reply_lock = waitable.guard();
            reply = std::string(msg);
            waitable.notify_all();
        };
        const bool connected = navigator.ws_connect(loopback_url("ws://localhost:3013"), "proto-two").has_value();
        if (connected)
        {
            navigator.ws_send("hello from navigator");
            waitable.wait_for(Duration(time::sec(2)), [&] { return reply.has_value(); });
            navigator.ws_close();
        }
        return std::make_pair(connected, reply);
    };

    auto [ok_connected, ok_reply] = run_ws("localhost:3099", "testuser", "testpass");
    EXPECT_TRUE(ok_connected);
    ASSERT_TRUE(ok_reply.has_value());
    EXPECT_EQ(*ok_reply, "hello world");

    // credentials, a scheme and a final slash in the url
    auto [url_connected, url_reply] = run_ws("http://testuser:testp%61ss@localhost:3099/", "", "");
    EXPECT_TRUE(url_connected);
    EXPECT_EQ(proxy.n_200, 2);
    EXPECT_EQ(url_reply, "hello world");

    // wrong credentials: proxy returns 407, connection must fail (proves proxy is actually used)
    auto [bad_connected, bad_reply] = run_ws("localhost:3099", "wrong", "creds");
    EXPECT_FALSE(bad_connected);
    EXPECT_FALSE(bad_reply.has_value());

    EXPECT_GE(proxy.n_200, 1);
    EXPECT_GE(proxy.n_407, 1);

    server.set_service_wait_stop(true);
    server.stop();
    proxy.stop();
}

TEST_F(TestNavigator, test_robots_txt_agents_of_a_group_share_its_rules)
{
#if defined(__SIHD_LINUX__)
    if constexpr (build::is_run_with_sanitizer)
        GTEST_SKIP() << "an address space limit does not work with sanitizers";

    GTEST_FLAG_SET(death_test_style, "threadsafe");

    EXPECT_EXIT(exit_after_robots_parse_under_memory_limit(), ::testing::ExitedWithCode(0), "");
#else
    GTEST_SKIP() << "needs an address space limit";
#endif
}

TEST_F(TestNavigator, test_robots_txt_comments_and_blank_lines_keep_the_group)
{
    RobotsTxt commented;
    commented.parse("User-agent: *\n# note\nDisallow: /\n");

    RobotsTxt spaced;
    spaced.parse("User-agent: *\n\nDisallow: /\n");

    EXPECT_FALSE(commented.is_allowed("anybot", "/page"));
    EXPECT_FALSE(spaced.is_allowed("anybot", "/page"));
}

TEST_F(TestNavigator, test_robots_txt_cache_is_bound_to_its_base_url)
{
    ServerScope open_site;
    open_site.server._webservice->set_entry_point("robots.txt", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("User-agent: *\nAllow: /\n");
    });
    open_site.start(3001);

    ServerScope closed_site;
    closed_site.server._webservice->set_entry_point("robots.txt", [](const HttpRequest &, HttpResponse & resp) {
        resp.set_plain_content("User-agent: *\nDisallow: /\n");
    });
    closed_site.start(3002);

    Navigator navigator;
    allow_local_targets(navigator);
    RobotsTxt robots;

    ASSERT_TRUE(robots.fetch(loopback_url("http://localhost:3001/api"), navigator));
    EXPECT_TRUE(robots.is_allowed("anybot", "/page"));

    ASSERT_TRUE(robots.fetch(loopback_url("http://localhost:3002/api"), navigator));
    EXPECT_FALSE(robots.is_allowed("anybot", "/page"));
}

TEST_F(TestNavigator, test_navigator_load_cookies_sends_them_with_the_next_request)
{
    ServerScope scope;
    scope.server._webservice->set_entry_point("check_cookie", [](const HttpRequest & req, HttpResponse & resp) {
        resp.set_plain_content(req.cookie("session").value_or(""));
    });
    scope.start();

    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string jar_path = fs::combine({tmp_dir.path(), "cookies.txt"});
    std::ofstream(jar_path) << "localhost\tFALSE\t/\tFALSE\t0\tsession\tabc123\n";

    Navigator navigator;
    allow_local_targets(navigator);
    ASSERT_TRUE(navigator.load_cookies(jar_path).has_value());

    auto resp = navigator.get(loopback_url("localhost:3001/api/check_cookie"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->content().cpp_str(), "abc123");
}

TEST_F(TestNavigator, test_navigator_save_cookies_writes_an_owner_only_file)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "no posix file mode";

#if !defined(__SIHD_WINDOWS__)
    const mode_t previous_mask = umask(022);
#endif

    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string jar_path = fs::combine({tmp_dir.path(), "cookies.txt"});

    Navigator navigator;
    ASSERT_TRUE(navigator.set_cookie("session", "abc123", "example.com").has_value());
    const auto saved = navigator.save_cookies(jar_path);

#if !defined(__SIHD_WINDOWS__)
    umask(previous_mask);
#endif

    ASSERT_TRUE(saved.has_value());
    using std::filesystem::perms;
    EXPECT_EQ(std::filesystem::status(jar_path).permissions(), perms::owner_read | perms::owner_write);
}

TEST_F(TestNavigator, test_navigator_save_cookies_reports_an_unwritable_path)
{
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string jar_path = fs::combine({tmp_dir.path(), "missing", "cookies.txt"});

    Navigator navigator;
    ASSERT_TRUE(navigator.set_cookie("session", "abc123", "example.com").has_value());

    const auto saved = navigator.save_cookies(jar_path);

    EXPECT_FALSE(saved.has_value());
}

TEST_F(TestNavigator, test_navigator_ssrf_guard_error_hides_the_url_password)
{
    Navigator navigator;
    navigator.clear_proxy();

    auto resp = navigator.get("http://user:hunter2@127.0.0.1:1/x");

    ASSERT_FALSE(resp.has_value());
    EXPECT_EQ(resp.error().message.find("hunter2"), std::string::npos) << resp.error().message;
}

TEST_F(TestNavigator, test_navigator_retry_after_negative_waits_only_the_backoff)
{
    ServerScope scope;
    std::atomic<int> calls {0};
    scope.server._webservice->set_entry_point("limited", [&calls](const HttpRequest &, HttpResponse & resp) {
        ++calls;
        resp.set_status(HttpStatus::TooManyRequests);
        resp.http_header().set_header("retry-after", "-9223372036854775807");
        resp.set_plain_content("slow down");
    });
    scope.start();

    Navigator navigator;
    allow_local_targets(navigator);
    navigator.set_retry(1, 1);

    Stopwatch stopwatch;
    auto resp = navigator.get(loopback_url("localhost:3001/api/limited"));
    const Duration elapsed = stopwatch.time();

    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(resp->status(), HttpStatus::TooManyRequests);
    EXPECT_EQ(calls.load(), 2);
    EXPECT_LT(elapsed, Duration(time::ms(500)));
}

TEST_F(TestNavigator, test_navigator_closed_wss_connection_leaves_openssl_usable)
{
    Navigator navigator;
    allow_local_targets(navigator);
    navigator.set_timeout(std::chrono::seconds(5));
    // nothing listens on the port 1: the TLS context starts, then ends with the failed connection
    ASSERT_FALSE(navigator.ws_connect("wss://127.0.0.1:1", "proto-two"));

    sihd::crypto::PrivateKey key;

    EXPECT_TRUE(key.generate_rsa(2048).has_value());
}

TEST_F(TestNavigator, test_navigator_ws_connect_refuses_control_characters_in_the_url)
{
    HeadCaptureServer capture;
    ASSERT_TRUE(capture.start());
    const std::string url = fmt::format("ws://localhost:{}/chat?x=1 HTTP/1.1\r\nX-Injected: yes\r\nZ: ",
                                        capture.port());

    Navigator navigator;
    allow_local_targets(navigator);

    auto connected = navigator.ws_connect(url, "proto-two");

    ASSERT_FALSE(connected.has_value());
    EXPECT_EQ(connected.error().code, ErrorCode::invalid_argument);
    EXPECT_EQ(capture.finish(), "");
}

TEST_F(TestNavigator, test_navigator_ws_delivers_a_fragmented_message_once)
{
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP_("has weird interaction with lws and tsan");

    BasicServerScope<BigMessageServer> scope;
    scope.start(3003);

    Navigator navigator;
    allow_local_targets(navigator);

    std::vector<std::string> messages;
    size_t received_size = 0;
    Waitable message_waitable;
    navigator.on_ws_text = [&](std::string_view message) {
        {
            auto message_lock = message_waitable.guard();
            messages.emplace_back(message);
            received_size += message.size();
        }
        message_waitable.notify_all();
    };

    ASSERT_TRUE(navigator.ws_connect(loopback_url("ws://localhost:3003"), "big-message"));
    ASSERT_TRUE(navigator.ws_send("go"));
    message_waitable.wait_for(Duration(time::sec(2)), [&] { return received_size >= big_message_size; });
    navigator.ws_close();

    ASSERT_EQ(messages.size(), 1u);
    EXPECT_EQ(messages.front(), std::string(big_message_size, 'a'));
}

TEST_F(TestNavigator, test_navigator_ws_close_from_a_callback_does_not_terminate)
{
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP_("has weird interaction with lws and tsan");

    run_ws_callback(CallbackAction::Close);
}

TEST_F(TestNavigator, test_navigator_ws_throwing_callback_does_not_terminate)
{
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP_("has weird interaction with lws and tsan");

    run_ws_callback(CallbackAction::Throw);
}

TEST_F(TestNavigator, test_navigator_ws_send_while_the_service_thread_runs)
{
    BasicServerScope<SimpleHttpServer> scope;
    scope.server.set_root_dir("test/resources/mount_point");
    scope.start(3003);

    Navigator navigator;
    allow_local_targets(navigator);
    ASSERT_TRUE(navigator.ws_connect(loopback_url("ws://localhost:3003"), "proto-two"));

    constexpr int messages_count = 500;
    for (int message = 0; message < messages_count; ++message)
        ASSERT_TRUE(navigator.ws_send("from the caller thread"));

    SimpleHttpServer & server = scope.server;
    EXPECT_TRUE(
        server._ws_waitable.wait_for(Duration(time::sec(5)), [&server] { return server._nread == messages_count; }));
    navigator.ws_close();
}

TEST_F(TestNavigator, test_navigator_ws_reconnects_from_a_callback)
{
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP_("has weird interaction with lws and tsan");

    BasicServerScope<BigMessageServer> scope;
    scope.start(3003);

    Navigator navigator;
    allow_local_targets(navigator);
    const std::string url = loopback_url("ws://localhost:3003");

    int opened = 0;
    int closed = 0;
    bool reconnection_accepted = false;
    Waitable open_waitable;
    navigator.on_ws_open = [&](std::string_view) {
        {
            auto open_lock = open_waitable.guard();
            ++opened;
        }
        open_waitable.notify_all();
    };
    navigator.on_ws_close = [&] {
        if (++closed == 1)
            reconnection_accepted = navigator.ws_connect(url, "big-message").has_value();
    };
    navigator.on_ws_text = [&](std::string_view) {
        navigator.ws_close();
    };

    ASSERT_TRUE(navigator.ws_connect(url, "big-message"));
    ASSERT_TRUE(navigator.ws_send("go"));

    EXPECT_TRUE(open_waitable.wait_for(Duration(time::sec(5)), [&] { return opened == 2; }));
    EXPECT_TRUE(reconnection_accepted);
    EXPECT_TRUE(navigator.ws_is_connected());
    navigator.ws_close();
}

TEST_F(TestNavigator, test_navigator_ws_failed_connection_from_a_callback_is_reported)
{
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP_("has weird interaction with lws and tsan");

    BasicServerScope<BigMessageServer> scope;
    scope.start(3003);

    Navigator navigator;
    allow_local_targets(navigator);
    const std::string url = loopback_url("ws://localhost:3003");

    int opened = 0;
    int errors = 0;
    std::string reason;
    Waitable waitable;
    navigator.on_ws_open = [&](std::string_view) {
        {
            auto lock = waitable.guard();
            ++opened;
        }
        waitable.notify_all();
    };
    navigator.on_ws_text = [&](std::string_view) {
        // nothing listens there
        (void)navigator.ws_connect("ws://127.0.0.1:1");
    };

    navigator.on_ws_error = [&](std::string_view error) {
        ++errors;
        reason = error;
        (void)navigator.ws_connect(url, "big-message");
    };

    ASSERT_TRUE(navigator.ws_connect(url, "big-message"));
    ASSERT_TRUE(navigator.ws_send("go"));

    EXPECT_TRUE(waitable.wait_for(Duration(time::sec(5)), [&] { return opened == 2; }));
    navigator.ws_close();
    EXPECT_EQ(errors, 1);
    EXPECT_FALSE(reason.empty());
}

TEST_F(TestNavigator, test_navigator_ws_close_from_the_open_callback)
{
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP_("has weird interaction with lws and tsan");

    BasicServerScope<BigMessageServer> scope;
    scope.start(3003);

    Navigator navigator;
    allow_local_targets(navigator);

    bool closed = false;
    Waitable close_waitable;
    navigator.on_ws_open = [&](std::string_view) {
        navigator.ws_close();
    };
    navigator.on_ws_close = [&] {
        {
            auto close_lock = close_waitable.guard();
            closed = true;
        }
        close_waitable.notify_all();
    };

    ASSERT_TRUE(navigator.ws_connect(loopback_url("ws://localhost:3003"), "big-message"));

    EXPECT_TRUE(close_waitable.wait_for(Duration(time::sec(5)), [&] { return closed; }));
    EXPECT_FALSE(navigator.ws_is_connected());
    EXPECT_FALSE(navigator.ws_send("after the close"));
}

TEST_F(TestNavigator, test_navigator_https_cookie_domain_makes_a_secure_cookie)
{
    Navigator navigator;
    ASSERT_TRUE(navigator.set_cookie("session", "abc123", "https://example.com").has_value());

    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);
    const std::string jar_path = fs::combine({tmp_dir.path(), "cookies.txt"});
    ASSERT_TRUE(navigator.save_cookies(jar_path).has_value());

    const auto jar = fs::read_all(jar_path);
    ASSERT_TRUE(jar.has_value());
    EXPECT_EQ(*jar, "# Netscape HTTP Cookie File\n.example.com\tTRUE\t/\tTRUE\t0\tsession\tabc123\n");
}

TEST_F(TestNavigator, test_navigator_ws_message_over_the_bound_closes_the_connection)
{
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP_("has weird interaction with lws and tsan");

    BasicServerScope<BigMessageServer> scope;
    scope.start(3003);

    Navigator navigator;
    allow_local_targets(navigator);

    int messages = 0;
    bool closed = false;
    Waitable close_waitable;
    navigator.on_ws_text = [&](std::string_view) {
        ++messages;
    };
    navigator.on_ws_close = [&] {
        {
            auto close_lock = close_waitable.guard();
            closed = true;
        }
        close_waitable.notify_all();
    };

    ASSERT_TRUE(navigator.ws_connect(loopback_url("ws://localhost:3003"), "big-message"));
    ASSERT_TRUE(navigator.ws_send("over the client bound"));

    EXPECT_TRUE(close_waitable.wait_for(Duration(time::sec(5)), [&] { return closed; }));
    EXPECT_EQ(messages, 0);
    EXPECT_FALSE(navigator.ws_is_connected());
}

TEST_F(TestNavigator, test_navigator_ws_throwing_open_callback_closes_the_connection)
{
    if constexpr (build::is_run_with_tsan)
        GTEST_SKIP_("has weird interaction with lws and tsan");

    BasicServerScope<BigMessageServer> scope;
    scope.start(3003);

    Navigator navigator;
    allow_local_targets(navigator);

    bool closed = false;
    Waitable close_waitable;
    navigator.on_ws_open = [](std::string_view) {
        throw std::runtime_error("user hook failure");
    };
    navigator.on_ws_close = [&] {
        {
            auto close_lock = close_waitable.guard();
            closed = true;
        }
        close_waitable.notify_all();
    };

    ASSERT_TRUE(navigator.ws_connect(loopback_url("ws://localhost:3003"), "big-message"));

    EXPECT_TRUE(close_waitable.wait_for(Duration(time::sec(5)), [&] { return closed; }));
    EXPECT_FALSE(navigator.ws_is_connected());
}

} // namespace test
