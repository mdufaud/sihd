#ifndef __SIHD_SMTP_SMTPCLIENT_HPP__
#define __SIHD_SMTP_SMTPCLIENT_HPP__

#include <string>

#include <sihd/curl/Request.hpp>
#include <sihd/smtp/Mail.hpp>
#include <sihd/util/Duration.hpp>
#include <sihd/util/Result.hpp>

namespace sihd::smtp
{

class SmtpClient
{
    public:
        SmtpClient();
        ~SmtpClient();

        // smtp://host:port upgrades with STARTTLS, smtps://host:port starts in TLS; send() refuses other schemes
        sihd::util::Result<void> set_url(const std::string & url);
        sihd::util::Result<void> set_userpass(const std::string & user, const std::string & password);
        sihd::util::Result<void> set_ssl_verify(bool verify_peer, bool verify_host);
        sihd::util::Result<void> set_timeout(sihd::util::Duration duration);
        sihd::util::Result<void> set_connect_timeout(sihd::util::Duration duration);
        // on by default: an smtp:// server without STARTTLS is refused; off, STARTTLS is still tried
        void set_require_tls(bool active);

        // a mail without date or message id gets the current date and a random id on the sender domain
        sihd::util::Result<void> send(const Mail & mail);

    private:
        sihd::curl::Request _request;
        bool _require_tls = true;
};

} // namespace sihd::smtp

#endif
