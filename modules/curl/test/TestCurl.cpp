#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <sihd/curl.hpp>
#include <sihd/util/str.hpp>

using enum sihd::util::ErrorCode;

namespace test
{

using namespace sihd::curl;
using namespace sihd::util;

namespace
{

class TempDir
{
    public:
        TempDir()
        {
            const std::string suffix = std::to_string(std::random_device {}());
            std::filesystem::path candidate = std::filesystem::temp_directory_path() / ("sihd_curl_test_" + suffix);
            if (std::filesystem::create_directory(candidate))
                _path = candidate;
        }

        ~TempDir() { std::filesystem::remove_all(_path); }

        const std::filesystem::path & path() const { return _path; }

    private:
        std::filesystem::path _path;
};

std::string make_file_url(const TempDir & dir, const std::string & filename, const std::string & content)
{
    std::filesystem::path path = dir.path() / filename;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << content;
    return "file:///" + std::filesystem::absolute(path).generic_string();
}

std::string read_file(const TempDir & dir, const std::string & filename)
{
    std::ifstream file(dir.path() / filename, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

} // namespace

TEST(TestCurl, test_version)
{
    EXPECT_TRUE(version().rfind("libcurl/", 0) == 0);
}

TEST(TestCurl, test_resolve_url)
{
    const std::string base = "http://a/b/c/d;p?q";

    EXPECT_EQ(resolve_url(base, "g").value_or("error"), "http://a/b/c/g");
    EXPECT_EQ(resolve_url(base, "../g").value_or("error"), "http://a/b/g");
    EXPECT_EQ(resolve_url(base, "/g").value_or("error"), "http://a/g");
    EXPECT_EQ(resolve_url(base, "//g").value_or("error"), "http://g/");
    EXPECT_EQ(resolve_url(base, "?y").value_or("error"), "http://a/b/c/d;p?y");
    EXPECT_EQ(resolve_url(base, "https://x/y").value_or("error"), "https://x/y");
    EXPECT_EQ(resolve_url("localhost:3001/api/meta", "dest").value_or("error"), "http://localhost:3001/api/dest");
    EXPECT_FALSE(resolve_url("", "g").has_value());
}

TEST(TestCurl, test_request_file_transfer)
{
    TempDir dir;
    ASSERT_FALSE(dir.path().empty());
    const std::string content = "hello sihd curl";
    const std::string url = make_file_url(dir, "transfer.txt", content);

    Request request;
    std::string received;
    auto callback_set = request.set_write_callback([&received](ArrByteView data) {
        received.append((const char *)data.buf(), data.size());
        return true;
    });
    ASSERT_TRUE(callback_set.has_value());
    ASSERT_TRUE(request.set_url(url).has_value());
    EXPECT_TRUE(request.perform().has_value());
    EXPECT_EQ(received, content);
    EXPECT_TRUE(request.content_type().empty());
}

TEST(TestCurl, test_request_upload)
{
    TempDir dir;
    ASSERT_FALSE(dir.path().empty());
    const std::string content = "uploaded by sihd";
    const std::string url = "file:///" + std::filesystem::absolute(dir.path() / "upload.txt").generic_string();

    Request request;
    size_t offset = 0;
    auto callback_set = request.set_read_callback([&content, &offset](char *buffer, size_t capacity) {
        size_t count = std::min(capacity, content.size() - offset);
        std::memcpy(buffer, content.data() + offset, count);
        offset += count;
        return count;
    });
    ASSERT_TRUE(callback_set.has_value());
    EXPECT_TRUE(request.set_upload(true));
    EXPECT_TRUE(request.set_infilesize((int64_t)content.size()));
    ASSERT_TRUE(request.set_url(url).has_value());
    EXPECT_TRUE(request.perform().has_value());
    EXPECT_EQ(offset, content.size());
    EXPECT_EQ(read_file(dir, "upload.txt"), content);
}

TEST(TestCurl, test_request_move)
{
    TempDir dir;
    ASSERT_FALSE(dir.path().empty());
    const std::string content = "moved request";
    const std::string url = make_file_url(dir, "move.txt", content);

    Request request;
    ASSERT_TRUE(request.set_url(url).has_value());

    Request moved(std::move(request));
    std::string received;
    auto callback_set = moved.set_write_callback([&received](ArrByteView data) {
        received.append((const char *)data.buf(), data.size());
        return true;
    });
    ASSERT_TRUE(callback_set.has_value());
    EXPECT_TRUE(moved.perform().has_value());
    EXPECT_EQ(received, content);

    auto defunct_set = request.set_url(url);
    ASSERT_FALSE(defunct_set.has_value());
    EXPECT_EQ(defunct_set.error().code, not_initialized);
    EXPECT_EQ(defunct_set.error().message, "no curl handle");
    auto defunct = request.perform();
    ASSERT_FALSE(defunct.has_value());
    EXPECT_EQ(defunct.error().code, not_initialized);
    request.reset();

    Request target;
    target = std::move(moved);
    EXPECT_TRUE(target.perform().has_value());
}

TEST(TestCurl, test_request_write_abort)
{
    TempDir dir;
    ASSERT_FALSE(dir.path().empty());
    const std::string content = "0123456789";
    const std::string url = make_file_url(dir, "abort.txt", content);

    Request request;
    size_t received = 0;
    auto callback_set = request.set_write_callback([&received](ArrByteView data) {
        received += data.size();
        return false;
    });
    ASSERT_TRUE(callback_set.has_value());
    ASSERT_TRUE(request.set_url(url).has_value());
    EXPECT_FALSE(request.perform().has_value());
    EXPECT_GT(received, 0u);
}

TEST(TestCurl, test_request_error)
{
    Request request;
    // environment proxies would answer for the unreachable endpoint
    EXPECT_TRUE(request.set_proxy(""));
    ASSERT_TRUE(request.set_url("http://127.0.0.1:1/").has_value());
    ASSERT_TRUE(request.set_connect_timeout(Duration(std::chrono::milliseconds(500))).has_value());
    auto failed = request.perform();
    ASSERT_FALSE(failed.has_value());
    EXPECT_EQ(failed.error().code, io_error);
    EXPECT_FALSE(request.last_error().empty());
}

TEST(TestCurl, test_request_cookies)
{
    Request request;
    EXPECT_TRUE(request.set_cookie_engine());
    EXPECT_TRUE(request.add_cookie("localhost\tFALSE\t/\tFALSE\t0\tsihd\tvalue"));

    std::vector<std::string> lines = request.cookie_list();
    ASSERT_EQ(lines.size(), 1u);
    auto parts = str::split(lines[0], "\t");
    ASSERT_GE(parts.size(), 7u);
    EXPECT_EQ(parts[5], "sihd");
    EXPECT_EQ(parts[6], "value");

    EXPECT_TRUE(request.clear_cookies());
    EXPECT_TRUE(request.cookie_list().empty());
}

TEST(TestCurl, test_request_options)
{
    Request request;
    EXPECT_TRUE(request.set_verbose(false));
    EXPECT_TRUE(request.set_follow_location(true));
    EXPECT_TRUE(request.set_timeout(Duration(std::chrono::seconds(3))));
    EXPECT_TRUE(request.set_user_agent("sihd"));
    EXPECT_TRUE(request.set_ssl_verify(true, true));
    EXPECT_TRUE(request.set_userpass("user", "pass"));
    EXPECT_TRUE(request.set_auth(Auth::Basic));

    EXPECT_TRUE(request.set_proxy("http://localhost:8080", Proxy::Http));
    EXPECT_TRUE(request.set_proxy_auth("user", "pass"));
    EXPECT_TRUE(request.set_body("body"));
    EXPECT_TRUE(request.set_custom_request("GET"));
    EXPECT_TRUE(request.set_accept_encoding(""));
    EXPECT_TRUE(request.set_http_2_tls(false));
    request.reset();
}

TEST(TestCurl, test_request_resolve)
{
    Request request;
    EXPECT_FALSE(request.set_resolve("", 80, {"127.0.0.1"}));
    EXPECT_FALSE(request.set_resolve("a:b", 80, {"127.0.0.1"}));
    EXPECT_FALSE(request.set_resolve("a,b", 80, {"127.0.0.1"}));
    EXPECT_FALSE(request.set_resolve("host", 0, {"127.0.0.1"}));
    EXPECT_FALSE(request.set_resolve("host", 70000, {"127.0.0.1"}));
    EXPECT_FALSE(request.set_resolve("host", 80, {"127.0.0.1,10.0.0.1"}));
    EXPECT_FALSE(request.set_resolve("host", 80, {"127.0.0.1", ""}));

    EXPECT_TRUE(request.set_resolve("host.example", 80, {"127.0.0.1", "::1"}));
    EXPECT_TRUE(request.set_resolve({}, 0, {}));
}

TEST(TestCurl, test_header_list_refuses_line_breaks)
{
    HeaderList list;
    auto refused = list.append("X: a\r\nY: b");
    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error().code, invalid_argument);
    EXPECT_EQ(refused.error().message, "header line holds a line break or NUL byte");
    EXPECT_TRUE(list.empty());
}

TEST(TestCurl, test_header_list)
{
    HeaderList list;
    EXPECT_TRUE(list.empty());
    EXPECT_TRUE(list.append("Content-Type: application/json"));
    EXPECT_TRUE(list.append("Accept: text/html"));
    EXPECT_EQ(list.size(), 2u);

    std::vector<std::string> lines = list.lines();
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_EQ(lines[0], "Content-Type: application/json");
    EXPECT_EQ(lines[1], "Accept: text/html");

    HeaderList moved(std::move(list));
    EXPECT_EQ(moved.size(), 2u);
    EXPECT_TRUE(list.empty());

    HeaderList assigned;
    assigned = std::move(moved);
    EXPECT_EQ(assigned.size(), 2u);
    EXPECT_TRUE(moved.empty());
    EXPECT_EQ(moved.size(), 0u);
}

TEST(TestCurl, test_mime)
{
    TempDir dir;
    ASSERT_FALSE(dir.path().empty());

    Request request;
    Mime mime;

    std::vector<uint8_t> binary = {0, 1, 2, 255};
    mime.add_part().name("field").data("value");
    mime.add_part().name("bin").data(binary);
    const std::filesystem::path part_file = dir.path() / "part.txt";
    {
        std::ofstream out(part_file);
        out << "mime file";
    }
    mime.add_part().name("file").file(part_file.string()).filename("renamed.txt").content_type("text/plain");

    EXPECT_TRUE(request.set_mime(mime));
    // a file:// transfer never produces the mime body: the wire format is
    // asserted by the http module tests against a real server
    ASSERT_TRUE(request.set_url(make_file_url(dir, "mime.txt", "unused")).has_value());
    ASSERT_TRUE(request.set_write_callback([](ArrByteView) { return true; }).has_value());
    EXPECT_TRUE(request.perform().has_value());

    Mime::Part empty;
    empty.name("x").data("y").content_type("text/plain");
}

TEST(TestCurl, test_mime_part_survives_next_parts)
{
    Mime mime;
    Mime::Part first = mime.add_part();
    for (int i = 0; i < 16; ++i)
        mime.add_part();

    first.name("first");

    EXPECT_EQ(mime.parts().front().name, "first");
}

TEST(TestCurl, test_request_error_hides_the_url_password)
{
    Request request;
    ASSERT_TRUE(request.set_proxy("").has_value());
    ASSERT_TRUE(request.set_url("http://user:hunter2@127.0.0.1:1/").has_value());

    const auto failed = request.perform();

    ASSERT_FALSE(failed.has_value());
    EXPECT_EQ(failed.error().message.find("hunter2"), std::string::npos) << failed.error().message;
}

TEST(TestCurl, test_request_survives_a_throwing_write_callback)
{
    TempDir dir;
    Request request;
    bool throws = true;
    std::string received;
    ASSERT_TRUE(request.set_url(make_file_url(dir, "throw.txt", "content")));
    ASSERT_TRUE(request.set_write_callback([&](ArrByteView data) {
        if (throws)
            throw std::runtime_error("user callback failure");
        received.append((const char *)data.buf(), data.size());
        return true;
    }));

    const auto aborted = request.perform();
    ASSERT_FALSE(aborted.has_value());
    EXPECT_EQ(aborted.error().code, interrupted);

    throws = false;
    EXPECT_TRUE(request.perform().has_value());
    EXPECT_EQ(received, "content");
}

TEST(TestCurl, test_request_user_agent_refuses_line_breaks)
{
    Request request;

    const auto refused = request.set_user_agent("agent\r\nX-Injected: yes");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error().code, invalid_argument);
}

TEST(TestCurl, test_request_custom_method_refuses_line_breaks)
{
    Request request;

    const auto refused = request.set_custom_request("GET / HTTP/1.1\r\nX-Injected: yes\r\n");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error().code, invalid_argument);
}

TEST(TestCurl, test_request_mail_envelope)
{
    Request request;

    const auto sender_refused = request.set_mail_from("a@example.com>\r\nRCPT TO:<b@example.com");
    ASSERT_FALSE(sender_refused.has_value());
    EXPECT_EQ(sender_refused.error().code, invalid_argument);
    EXPECT_EQ(sender_refused.error().message, "line break in the mail sender");

    const auto rcpt_refused = request.set_mail_rcpt({"a@example.com", std::string("b@example.com\0", 14)});
    ASSERT_FALSE(rcpt_refused.has_value());
    EXPECT_EQ(rcpt_refused.error().code, invalid_argument);
    EXPECT_EQ(rcpt_refused.error().message, "line break in a mail recipient");

    EXPECT_TRUE(request.set_mail_from(""));
    EXPECT_TRUE(request.set_mail_from("a@example.com"));
    EXPECT_TRUE(request.set_mail_rcpt({}));
    EXPECT_TRUE(request.set_mail_rcpt({"a@example.com", "b@example.com"}));
    EXPECT_TRUE(request.set_use_ssl(UseSsl::All));
}

TEST(TestCurl, test_redact_url_masks_userinfo_and_control_characters)
{
    EXPECT_EQ(redact_url("http://user:pw@host:80/a@b"), "http://***@host:80/a@b");
    EXPECT_EQ(redact_url("user:pw@host/?u=http://a"), "***@host/?u=http://a");
    EXPECT_EQ(redact_url("http://host/a\nb"), "http://host/a\\x0ab");
}

} // namespace test
