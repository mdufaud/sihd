#include <algorithm>
#include <cstring>
#include <string_view>

#include <sihd/smtp/SmtpClient.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Error.hpp>
#include <sihd/util/Timestamp.hpp>
#include <sihd/util/str.hpp>

namespace sihd::smtp
{

using namespace sihd::util;

namespace
{

constexpr size_t message_id_length = 24;

std::string random_message_id(std::string_view sender)
{
    // a sender without '@' gets the whole string here, then encode() refuses it
    const std::string_view domain = sender.substr(sender.rfind('@') + 1);
    return str::generate_random_printable(message_id_length) + "@" + std::string(domain);
}

} // namespace

SmtpClient::SmtpClient() = default;

SmtpClient::~SmtpClient() = default;

Result<void> SmtpClient::set_url(const std::string & url)
{
    return _request.set_url(url);
}

Result<void> SmtpClient::set_userpass(const std::string & user, const std::string & password)
{
    return _request.set_userpass(user, password);
}

Result<void> SmtpClient::set_ssl_verify(bool verify_peer, bool verify_host)
{
    return _request.set_ssl_verify(verify_peer, verify_host);
}

Result<void> SmtpClient::set_timeout(Duration duration)
{
    return _request.set_timeout(duration);
}

Result<void> SmtpClient::set_connect_timeout(Duration duration)
{
    return _request.set_connect_timeout(duration);
}

void SmtpClient::set_require_tls(bool active)
{
    _require_tls = active;
}

Result<void> SmtpClient::send(const Mail & mail)
{
    Mail stamped = mail;
    if (!stamped.has_date())
        stamped.set_date(Timestamp::now());
    if (!stamped.has_message_id())
        stamped.set_message_id(random_message_id(stamped.from()));
    auto encoded = stamped.encode();
    SIHD_UNEXPECTED_RETURN(encoded);
    const std::string & message = *encoded;

    // any other scheme would upload the mail and the credentials with another protocol
    auto protocols_set = _request.set_protocols("smtp,smtps");
    SIHD_UNEXPECTED_RETURN(protocols_set);
    auto ssl_set = _request.set_use_ssl(_require_tls ? curl::UseSsl::All : curl::UseSsl::Try);
    SIHD_UNEXPECTED_RETURN(ssl_set);
    auto from_set = _request.set_mail_from(stamped.from());
    SIHD_UNEXPECTED_RETURN(from_set);
    auto rcpt_set = _request.set_mail_rcpt(stamped.recipients());
    SIHD_UNEXPECTED_RETURN(rcpt_set);

    size_t offset = 0;
    auto read_set = _request.set_read_callback([&message, &offset](char *buffer, size_t capacity) {
        const size_t size = std::min(capacity, message.size() - offset);
        memcpy(buffer, message.data() + offset, size);
        offset += size;
        return size;
    });
    SIHD_UNEXPECTED_RETURN(read_set);
    // the callback refers to this frame
    Defer clear_read([this] { (void)_request.set_read_callback(nullptr); });
    auto upload_set = _request.set_upload(true);
    SIHD_UNEXPECTED_RETURN(upload_set);
    auto size_set = _request.set_infilesize(static_cast<int64_t>(message.size()));
    SIHD_UNEXPECTED_RETURN(size_set);
    return _request.perform();
}

} // namespace sihd::smtp
