#include <algorithm>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <sihd/smtp/Mail.hpp>
#include <sihd/util/Error.hpp>
#include <sihd/util/str.hpp>

namespace sihd::smtp
{

using namespace sihd::util;
using enum sihd::util::ErrorCode;

namespace
{

// RFC 2047: a line holding an encoded-word is at most 76 chars
constexpr size_t encoded_word_line = 76;
// "=?UTF-8?B?" and "?="
constexpr size_t encoded_word_framing = 12;
constexpr size_t base64_line_length = 76;
// RFC 5322 hard limit of a line, CRLF excluded
constexpr size_t max_line_length = 998;
// no base64 line nor encoded-word starts with "--": no part can hold the delimiter
constexpr std::string_view boundary = "=_mixed_boundary";

bool has_control(std::string_view text)
{
    return std::ranges::any_of(text, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte < 0x20 || byte == 0x7F;
    });
}

bool is_ascii(std::string_view text)
{
    return std::ranges::all_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x80; });
}

bool is_atext(char c)
{
    const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    const bool digit = c >= '0' && c <= '9';
    return alpha || digit || std::string_view("!#$%&'*+-/=?^_`{|}~").find(c) != std::string_view::npos;
}

// bare addr-spec: printable ascii without the specials of a mailbox, one '@' between two non-empty parts
bool valid_address(std::string_view address)
{
    const bool printable = std::ranges::all_of(address, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte > 0x20 && byte < 0x7F && std::string_view("<>()[],;:\\\"").find(c) == std::string_view::npos;
    });
    const size_t at = address.rfind('@');
    return printable && at != std::string_view::npos && at > 0 && at + 1 < address.size();
}

size_t last_line_length(std::string_view text, size_t column)
{
    const size_t fold = text.rfind("\r\n");
    return fold == std::string_view::npos ? column + text.size() : text.size() - fold - 2;
}

// the first word starts at column, the next ones on folded lines
std::string encoded_words(std::string_view text, size_t column)
{
    std::string words;
    while (!text.empty())
    {
        // 4 chars of base64 carry 3 bytes; a word always holds one group, however far its line starts
        const size_t used = std::min(column + encoded_word_framing, encoded_word_line - 4);
        const size_t budget = (encoded_word_line - used) / 4 * 3;

        size_t cut = std::min(text.size(), budget);
        // a utf-8 continuation byte is 10xxxxxx: never split a character
        while (cut > 0 && cut < text.size() && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
            --cut;
        if (cut == 0)
            cut = std::min(text.size(), budget);

        if (!words.empty())
            words += "\r\n ";
        words += "=?UTF-8?B?" + str::to_base64(text.substr(0, cut)) + "?=";
        text.remove_prefix(cut);
        column = 1;
    }
    return words;
}

std::string quoted(std::string_view text)
{
    std::ostringstream stream;
    stream << std::quoted(text);
    return stream.str();
}

std::string unstructured(std::string_view text, size_t column)
{
    return is_ascii(text) ? std::string(text) : encoded_words(text, column);
}

std::string phrase(std::string_view name, size_t column)
{
    if (!is_ascii(name))
        return encoded_words(name, column);
    if (std::ranges::all_of(name, [](char c) { return c == ' ' || is_atext(c); }))
        return std::string(name);
    return quoted(name);
}

std::string mailbox(std::string_view address, std::string_view name, size_t column)
{
    if (name.empty())
        return std::string(address);
    const std::string words = phrase(name, column);
    const std::string angle_addr = fmt::format("<{}>", address);
    // the line of an encoded-word stays within its limit: the address goes to a folded line
    if (!is_ascii(name) && last_line_length(words, column) + 1 + angle_addr.size() > encoded_word_line)
        return words + "\r\n " + angle_addr;
    return words + " " + angle_addr;
}

template <typename Mailboxes>
std::string mailbox_list(const Mailboxes & list, size_t column)
{
    std::string joined;
    for (const auto & entry : list)
    {
        if (!joined.empty())
        {
            joined += ",\r\n ";
            column = 1;
        }
        joined += mailbox(entry.address, entry.name, column);
    }
    return joined;
}

// RFC 2231 extended value for non-ascii: an encoded-word is not allowed in a parameter
std::string filename_parameter(std::string_view filename)
{
    if (is_ascii(filename))
        return "filename=" + quoted(filename);
    std::string encoded = "filename*=UTF-8''";
    for (char c : filename)
    {
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (alnum || std::string_view("!#$&+-.^_`|~").find(c) != std::string_view::npos)
            encoded += c;
        else
            encoded += fmt::format("%{:02X}", static_cast<unsigned char>(c));
    }
    return encoded;
}

std::string base64_lines(const void *data, size_t size)
{
    const std::string encoded = str::to_base64(data, size);
    std::string lines;
    lines.reserve(encoded.size() + (encoded.size() / base64_line_length + 1) * 2);
    for (size_t i = 0; i < encoded.size(); i += base64_line_length)
    {
        lines.append(encoded, i, base64_line_length);
        lines += "\r\n";
    }
    return lines;
}

bool has_long_line(std::string_view text)
{
    size_t start = 0;
    while (start < text.size())
    {
        const size_t end = std::min(text.find("\r\n", start), text.size());
        if (end - start > max_line_length)
            return true;
        start = end + 2;
    }
    return false;
}

} // namespace

void Mail::set_from(const std::string & address, const std::string & name)
{
    _from = {address, name};
}

void Mail::add_to(const std::string & address, const std::string & name)
{
    _to.push_back({address, name});
}

void Mail::add_cc(const std::string & address, const std::string & name)
{
    _cc.push_back({address, name});
}

void Mail::add_bcc(const std::string & address)
{
    _bcc.push_back(address);
}

void Mail::set_subject(const std::string & subject)
{
    _subject = subject;
}

void Mail::set_body(const std::string & body, const std::string & content_type)
{
    _body = body;
    _body_type = content_type;
}

void Mail::add_attachment(const std::string & filename, ArrByteView data, const std::string & content_type)
{
    _attachments.push_back({filename, std::vector<uint8_t>(data.buf(), data.buf() + data.size()), content_type});
}

void Mail::set_date(Timestamp date)
{
    _date = date;
}

void Mail::set_message_id(const std::string & id)
{
    _message_id = id;
}

const std::string & Mail::from() const
{
    return _from.address;
}

std::vector<std::string> Mail::recipients() const
{
    std::vector<std::string> recipients;
    for (const Mailbox & mailbox : _to)
        recipients.push_back(mailbox.address);
    for (const Mailbox & mailbox : _cc)
        recipients.push_back(mailbox.address);
    recipients.insert(recipients.end(), _bcc.begin(), _bcc.end());
    return recipients;
}

bool Mail::has_date() const
{
    return _date.has_value();
}

bool Mail::has_message_id() const
{
    return !_message_id.empty();
}

Result<std::string> Mail::encode() const
{
    if (_from.address.empty())
        return std::unexpected(Error(invalid_argument, "mail has no sender"));
    if (_to.empty() && _cc.empty() && _bcc.empty())
        return std::unexpected(Error(invalid_argument, "mail has no recipient"));
    if (!valid_address(_from.address))
        return std::unexpected(Error(invalid_argument, "invalid sender address"));
    const std::vector<std::string> recipient_addresses = recipients();
    if (!std::ranges::all_of(recipient_addresses, valid_address))
        return std::unexpected(Error(invalid_argument, "invalid recipient address"));

    std::vector<std::pair<std::string_view, std::string_view>> fields = {
        {_from.name, "sender name"},
        {_subject, "subject"},
        {_message_id, "message id"},
        {_body_type, "body content type"},
    };
    for (const std::vector<Mailbox> *list : {&_to, &_cc})
    {
        for (const Mailbox & mailbox : *list)
            fields.emplace_back(mailbox.name, "recipient name");
    }
    for (const Attachment & attachment : _attachments)
    {
        fields.emplace_back(attachment.filename, "attachment filename");
        fields.emplace_back(attachment.content_type, "attachment content type");
    }
    for (const auto & [value, what] : fields)
    {
        if (has_control(value))
            return std::unexpected(Error(invalid_argument, "control character in the {}", what));
    }

    std::string message;
    if (_date)
        message += "Date: " + _date->format("%a, %d %b %Y %H:%M:%S +0000", std::locale::classic()) + "\r\n";
    message += "From: " + mailbox(_from.address, _from.name, std::string_view("From: ").size()) + "\r\n";
    if (!_to.empty())
        message += "To: " + mailbox_list(_to, std::string_view("To: ").size()) + "\r\n";
    if (!_cc.empty())
        message += "Cc: " + mailbox_list(_cc, std::string_view("Cc: ").size()) + "\r\n";
    if (!_message_id.empty())
        message += "Message-ID: <" + _message_id + ">\r\n";
    if (!_subject.empty())
        message += "Subject: " + unstructured(_subject, std::string_view("Subject: ").size()) + "\r\n";
    message += "MIME-Version: 1.0\r\n";

    const std::string body_part = "Content-Type: " + _body_type + "\r\nContent-Transfer-Encoding: base64\r\n\r\n"
                                  + base64_lines(_body.data(), _body.size());
    if (_attachments.empty())
    {
        message += body_part;
    }
    else
    {
        message += fmt::format("Content-Type: multipart/mixed; boundary=\"{}\"\r\n\r\n--{}\r\n", boundary, boundary);
        message += body_part;
        for (const Attachment & attachment : _attachments)
        {
            message += fmt::format("--{}\r\nContent-Type: {}\r\nContent-Disposition: attachment; {}\r\n"
                                   "Content-Transfer-Encoding: base64\r\n\r\n",
                                   boundary,
                                   attachment.content_type,
                                   filename_parameter(attachment.filename));
            message += base64_lines(attachment.data.data(), attachment.data.size());
        }
        message += fmt::format("--{}--\r\n", boundary);
    }
    // base64 lines are short: only a header can break the limit
    if (has_long_line(message))
        return std::unexpected(Error(invalid_argument, "header line longer than 998 octets"));
    return message;
}

} // namespace sihd::smtp
