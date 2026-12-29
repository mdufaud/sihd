#ifndef __SIHD_SMTP_MAIL_HPP__
#define __SIHD_SMTP_MAIL_HPP__

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <sihd/util/ArrayView.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/Timestamp.hpp>

namespace sihd::smtp
{

class Mail
{
    public:
        static constexpr const char *default_body_type = "text/plain; charset=utf-8";

        void set_from(const std::string & address, const std::string & name = "");
        void add_to(const std::string & address, const std::string & name = "");
        void add_cc(const std::string & address, const std::string & name = "");
        // envelope only: never written in the headers
        void add_bcc(const std::string & address);
        void set_subject(const std::string & subject);
        void set_body(const std::string & body, const std::string & content_type = default_body_type);
        void add_attachment(const std::string & filename,
                            sihd::util::ArrByteView data,
                            const std::string & content_type = "application/octet-stream");
        void set_date(sihd::util::Timestamp date);
        // without the angle brackets
        void set_message_id(const std::string & id);

        const std::string & from() const;
        // to, then cc, then bcc
        std::vector<std::string> recipients() const;
        bool has_date() const;
        bool has_message_id() const;

        // CRLF line endings; an unset date or message id is left out
        sihd::util::Result<std::string> encode() const;

    private:
        struct Mailbox
        {
                std::string address;
                std::string name;
        };

        struct Attachment
        {
                std::string filename;
                std::vector<uint8_t> data;
                std::string content_type;
        };

        Mailbox _from;
        std::vector<Mailbox> _to;
        std::vector<Mailbox> _cc;
        std::vector<std::string> _bcc;
        std::string _subject;
        std::string _body;
        std::string _body_type = default_body_type;
        std::vector<Attachment> _attachments;
        std::optional<sihd::util::Timestamp> _date;
        std::string _message_id;
};

} // namespace sihd::smtp

#endif
