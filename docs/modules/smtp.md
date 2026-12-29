# smtp

Mail composition and sending. `Mail` builds an RFC 5322 message with MIME parts; `SmtpClient` sends it through `curl` over SMTP with STARTTLS or over SMTPS.

| | |
|---|---|
| Depends on | `curl` |
| External libraries | none beyond curl |
| Platforms | Linux, Windows (not web or Android) |
| Build | `make m=smtp` |
| Header | `#include <sihd/smtp.hpp>` |

## Capabilities

### Mail

- `Mail::set_from(address, name)`, `add_to`, `add_cc`: mailboxes with an optional display name. `add_bcc(address)` adds an envelope recipient that never appears in the headers.
- `Mail::set_subject`, `set_body(body, content_type)` (`text/plain; charset=utf-8` by default), `add_attachment(filename, data, content_type)` (`application/octet-stream` by default).
- `Mail::set_date`, `set_message_id` (without angle brackets). Left unset, `encode()` writes neither header.
- `Mail::from()`, `recipients()` (to, then cc, then bcc), `has_date()`, `has_message_id()`.
- `Mail::encode()`: the message with CRLF line endings. Parts are base64, wrapped at 76 characters; a mail with attachments is `multipart/mixed`. Non-ASCII names and subject become RFC 2047 encoded-words, split on character boundaries so that no line holding one exceeds 76 characters; an ASCII name with specials becomes a quoted string. A non-ASCII filename is an RFC 2231 `filename*=UTF-8''...` parameter.
- `encode()` returns `invalid_argument` for a mail without sender or recipient, an address that is not a bare ASCII `local@domain` (no space, angle bracket, comma or other mailbox special), a control character in any other header field, filename or content type, or a header line over 998 octets.

### Sending

- `SmtpClient::set_url`: `smtp://host:port/domain` upgrades with STARTTLS, `smtps://host:port/domain` starts in TLS. The path is the domain sent in EHLO; without it curl sends the local host name. `send()` refuses any other scheme with `not_supported`.
- `SmtpClient::set_userpass`, `set_ssl_verify`, `set_timeout`, `set_connect_timeout`.
- `SmtpClient::set_require_tls`: on by default. An `smtp://` server that does not offer STARTTLS is refused with `not_supported` instead of receiving the mail in clear text. Off, STARTTLS is still tried and the mail goes in clear text only when the server cannot upgrade.
- `SmtpClient::send(mail)`: stamps the current date and a random message id on the sender domain when the mail has none, then sends it to every recipient. A refused recipient fails the send with `io_error`. An invalid mail fails before any connection.

## Example

Adapted from `modules/smtp/test/TestSmtpClient.cpp`.

```cpp
#include <sihd/smtp.hpp>

using namespace sihd::smtp;

Mail mail;
mail.set_from("alice@example.com", "Alice");
mail.add_to("bob@example.com");
mail.add_bcc("eve@example.com");
mail.set_subject("Hello");
mail.set_body("Hi Bob");

SmtpClient client;
if (!client.set_url("smtp://mail.example.com:587/client.example.com")
    || !client.set_userpass("alice", "secret"))
    return;

auto sent = client.send(mail);
if (!sent)
    return; // sent.error().code and .message say why
```

## Scripting

Not exposed to Lua or Python.
