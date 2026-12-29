#include <array>
#include <regex>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <sihd/net/IpAddr.hpp>
#include <sihd/net/Socket.hpp>
#include <sihd/smtp/Mail.hpp>
#include <sihd/smtp/SmtpClient.hpp>
#include <sihd/util/Logger.hpp>

namespace test
{

using namespace sihd::smtp;
using namespace sihd::util;
using enum sihd::util::ErrorCode;

namespace
{

constexpr int server_timeout_ms = 10000;
// RFC 5321 end of the mail data
constexpr std::string_view data_end = "\r\n.\r\n";

class FakeSmtpServer
{
    public:
        FakeSmtpServer()
        {
            if (!_listener.open(AF_INET, SOCK_STREAM, IPPROTO_TCP) || !_listener.bind(sihd::net::IpAddr::localhost(0))
                || !_listener.listen(1))
                ADD_FAILURE() << "fake smtp server could not listen";
        }

        ~FakeSmtpServer() { finish(); }

        void advertise_auth() { _advertise_auth = true; }
        // offered in EHLO, then refused: the server has no TLS
        void advertise_starttls() { _advertise_starttls = true; }
        void refuse_recipients() { _refuse_recipients = true; }

        void start()
        {
            _thread = std::thread([this] { _serve(); });
        }

        // the client must be gone first: curl keeps its connection open until then
        void finish()
        {
            if (_thread.joinable())
                _thread.join();
        }

        bool idle() { return !_listener.accept(0).has_value(); }

        // the path is the domain of the EHLO
        std::string url(std::string_view scheme = "smtp") const
        {
            return fmt::format("{}://127.0.0.1:{}/client.example.com", scheme, _listener.local_port().value_or(0));
        }

        // valid after finish()
        const std::vector<std::string> & commands() const { return _commands; }
        const std::string & data() const { return _data; }

    private:
        void _serve()
        {
            auto accepted = _listener.accept(server_timeout_ms);
            if (!accepted)
                return;
            sihd::net::Socket client(*accepted);
            (void)client.set_recv_timeout(server_timeout_ms);
            _client = &client;

            _send("220 fake.example.com ESMTP\r\n");
            std::string line;
            while (_read_until(line, "\r\n"))
            {
                _commands.push_back(line);
                if (!_answer(line))
                    break;
            }
            _client = nullptr;
        }

        bool _answer(const std::string & line)
        {
            if (line.starts_with("EHLO "))
                _send(_ehlo_reply());
            else if (line == "STARTTLS")
                _send("454 4.7.0 TLS not available\r\n");
            else if (line == "AUTH PLAIN")
                return _authenticate();
            else if (line.starts_with("MAIL FROM:"))
                _send("250 2.1.0 Ok\r\n");
            else if (line.starts_with("RCPT TO:"))
                _send(_refuse_recipients ? "550 5.1.1 No such user\r\n" : "250 2.1.5 Ok\r\n");
            else if (line == "DATA")
                return _receive_data();
            else if (line == "QUIT")
            {
                _send("221 2.0.0 Bye\r\n");
                return false;
            }
            else
                _send("502 5.5.2 Command not recognized\r\n");
            return true;
        }

        // "250-" continues a multiline reply, "250 " ends it
        std::string _ehlo_reply() const
        {
            std::vector<std::string> lines = {"fake.example.com"};
            if (_advertise_starttls)
                lines.emplace_back("STARTTLS");
            if (_advertise_auth)
                lines.emplace_back("AUTH PLAIN");
            std::string reply;
            for (size_t i = 0; i < lines.size(); ++i)
                reply += fmt::format("250{}{}\r\n", i + 1 < lines.size() ? '-' : ' ', lines[i]);
            return reply;
        }

        // empty 334 challenge, then the base64 credentials on their own line
        bool _authenticate()
        {
            _send("334 \r\n");
            std::string credentials;
            if (!_read_until(credentials, "\r\n"))
                return false;
            _commands.push_back(credentials);
            _send("235 2.7.0 Authentication successful\r\n");
            return true;
        }

        bool _receive_data()
        {
            _send("354 End data with <CR><LF>.<CR><LF>\r\n");
            if (!_read_until(_data, data_end))
                return false;
            _data += data_end;
            _send("250 2.0.0 Ok: queued\r\n");
            return true;
        }

        bool _read_until(std::string & out, std::string_view delimiter)
        {
            size_t found;
            while ((found = _buffer.find(delimiter)) == std::string::npos)
            {
                std::array<char, 4096> chunk;
                auto received = _client->receive(chunk.data(), chunk.size());
                if (!received || *received == 0)
                    return false;
                _buffer.append(chunk.data(), *received);
            }
            out = _buffer.substr(0, found);
            _buffer.erase(0, found + delimiter.size());
            return true;
        }

        void _send(std::string_view reply) { (void)_client->send_all(reply); }

        sihd::net::Socket _listener;
        sihd::net::Socket *_client = nullptr;
        std::thread _thread;
        bool _advertise_auth = false;
        bool _advertise_starttls = false;
        bool _refuse_recipients = false;
        std::string _buffer;
        std::vector<std::string> _commands;
        std::string _data;
};

} // namespace

class TestSmtpClient: public ::testing::Test
{
    protected:
        TestSmtpClient() { LoggerManager::stream(); }

        ~TestSmtpClient() override { LoggerManager::clear_loggers(); }

        static Mail dated_mail()
        {
            Mail mail;
            mail.set_from("alice@example.com", "Alice");
            mail.add_to("bob@example.com");
            mail.add_cc("carol@example.com");
            mail.add_bcc("eve@example.com");
            mail.set_subject("Hello");
            mail.set_body("Hi Bob");
            mail.set_date(Timestamp("2026/11/09 02:03:04"));
            mail.set_message_id("id1@example.com");
            return mail;
        }

        // the client goes out of scope before the server finishes: its QUIT ends the conversation
        static Result<void> send_through(FakeSmtpServer & server,
                                         const Mail & mail,
                                         bool keep_default_tls = false,
                                         const std::string & user = "",
                                         const std::string & password = "")
        {
            server.start();
            Result<void> sent;
            {
                SmtpClient client;
                EXPECT_TRUE(client.set_url(server.url()));
                EXPECT_TRUE(client.set_timeout(Duration(time::sec(10))));
                if (!user.empty())
                {
                    EXPECT_TRUE(client.set_userpass(user, password));
                }
                if (!keep_default_tls)
                    client.set_require_tls(false);
                sent = client.send(mail);
            }
            server.finish();
            return sent;
        }

        static std::vector<std::string> accepted_commands(std::vector<std::string> before_mail = {})
        {
            std::vector<std::string> commands = {"EHLO client.example.com"};
            commands.insert(commands.end(), before_mail.begin(), before_mail.end());
            for (const char *command : {"MAIL FROM:<alice@example.com>",
                                        "RCPT TO:<bob@example.com>",
                                        "RCPT TO:<carol@example.com>",
                                        "RCPT TO:<eve@example.com>",
                                        "DATA",
                                        "QUIT"})
                commands.emplace_back(command);
            return commands;
        }
};

TEST_F(TestSmtpClient, test_send)
{
    FakeSmtpServer server;
    const Mail mail = dated_mail();

    auto sent = send_through(server, mail);

    ASSERT_TRUE(sent.has_value()) << sent.error().message;
    EXPECT_EQ(server.commands(), accepted_commands());
    // base64 parts start no line with a dot: curl stuffs nothing and appends the terminator
    EXPECT_EQ(server.data(), mail.encode().value_or("") + ".\r\n");
}

TEST_F(TestSmtpClient, test_send_stamps_date_and_message_id)
{
    FakeSmtpServer server;
    Mail mail;
    mail.set_from("alice@example.com");
    mail.add_to("bob@example.com");

    auto sent = send_through(server, mail);

    ASSERT_TRUE(sent.has_value()) << sent.error().message;
    const std::regex stamped("Date: [A-Z][a-z]{2}, \\d{2} [A-Z][a-z]{2} \\d{4} \\d{2}:\\d{2}:\\d{2} \\+0000\r\n"
                             "From: alice@example\\.com\r\n"
                             "To: bob@example\\.com\r\n"
                             "Message-ID: <[A-Za-z0-9]{24}@example\\.com>\r\n"
                             "MIME-Version: 1\\.0\r\n"
                             "Content-Type: text/plain; charset=utf-8\r\n"
                             "Content-Transfer-Encoding: base64\r\n"
                             "\r\n"
                             "\\.\r\n");
    EXPECT_TRUE(std::regex_match(server.data(), stamped)) << server.data();
}

TEST_F(TestSmtpClient, test_tls_is_required_by_default)
{
    FakeSmtpServer server;

    auto sent = send_through(server, dated_mail(), true);

    ASSERT_FALSE(sent.has_value());
    EXPECT_EQ(sent.error().code, not_supported);
    EXPECT_EQ(sent.error().message, fmt::format("perform '{}': Requested SSL level failed", server.url()));
    // curl drops the connection without a QUIT
    EXPECT_EQ(server.commands(), (std::vector<std::string> {"EHLO client.example.com"}));
}

TEST_F(TestSmtpClient, test_starttls_is_tried_when_tls_is_not_required)
{
    FakeSmtpServer server;
    server.advertise_starttls();

    auto sent = send_through(server, dated_mail());

    ASSERT_TRUE(sent.has_value()) << sent.error().message;
    EXPECT_EQ(server.commands(), accepted_commands({"STARTTLS"}));
}

TEST_F(TestSmtpClient, test_auth_plain)
{
    FakeSmtpServer server;
    server.advertise_auth();

    auto sent = send_through(server, dated_mail(), false, "alice", "secret");

    ASSERT_TRUE(sent.has_value()) << sent.error().message;
    // base64 of "\0alice\0secret"
    EXPECT_EQ(server.commands(), accepted_commands({"AUTH PLAIN", "AGFsaWNlAHNlY3JldA=="}));
}

TEST_F(TestSmtpClient, test_other_schemes_are_refused)
{
    FakeSmtpServer server;

    SmtpClient client;
    ASSERT_TRUE(client.set_url(server.url("http")));
    ASSERT_TRUE(client.set_timeout(Duration(time::sec(10))));
    client.set_require_tls(false);
    auto sent = client.send(dated_mail());

    ASSERT_FALSE(sent.has_value());
    EXPECT_EQ(sent.error().code, not_supported);
    EXPECT_EQ(sent.error().message, fmt::format("perform '{}': Unsupported protocol", server.url("http")));
    EXPECT_TRUE(server.idle());
}

TEST_F(TestSmtpClient, test_refused_recipient_fails_the_send)
{
    FakeSmtpServer server;
    server.refuse_recipients();

    auto sent = send_through(server, dated_mail());

    ASSERT_FALSE(sent.has_value());
    EXPECT_EQ(sent.error().code, io_error);
    EXPECT_EQ(sent.error().message, fmt::format("perform '{}': Failed sending data to the peer", server.url()));
    EXPECT_TRUE(server.data().empty());
}

TEST_F(TestSmtpClient, test_invalid_mail_opens_no_connection)
{
    FakeSmtpServer server;
    Mail mail = dated_mail();
    mail.set_subject("Hi\r\nBcc: mallory@example.com");

    SmtpClient client;
    ASSERT_TRUE(client.set_url(server.url()));
    ASSERT_TRUE(client.set_timeout(Duration(time::sec(10))));
    auto sent = client.send(mail);

    ASSERT_FALSE(sent.has_value());
    EXPECT_EQ(sent.error().code, invalid_argument);
    EXPECT_EQ(sent.error().message, "control character in the subject");
    EXPECT_TRUE(server.idle());
}

} // namespace test
