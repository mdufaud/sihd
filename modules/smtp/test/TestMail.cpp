#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <sihd/smtp/Mail.hpp>
#include <sihd/util/Logger.hpp>

namespace test
{

using namespace sihd::smtp;
using namespace sihd::util;
using enum sihd::util::ErrorCode;

class TestMail: public ::testing::Test
{
    protected:
        TestMail() { LoggerManager::stream(); }

        ~TestMail() override { LoggerManager::clear_loggers(); }

        static Mail dated_mail()
        {
            Mail mail;
            mail.set_from("alice@example.com");
            mail.add_to("bob@example.com");
            mail.set_date(Timestamp("2026/11/09 02:03:04"));
            mail.set_message_id("id1@example.com");
            return mail;
        }

        static std::string encoded(const Mail & mail)
        {
            auto encoded = mail.encode();
            if (!encoded)
            {
                ADD_FAILURE() << encoded.error().message;
                return "";
            }
            return *encoded;
        }

        static void expect_refused(const Mail & mail, const std::string & message)
        {
            auto refused = mail.encode();
            ASSERT_FALSE(refused.has_value());
            EXPECT_EQ(refused.error().code, invalid_argument);
            EXPECT_EQ(refused.error().message, message);
        }

        static constexpr const char *date_line = "Date: Mon, 09 Nov 2026 02:03:04 +0000\r\n";
        static constexpr const char *text_part = "Content-Type: text/plain; charset=utf-8\r\n"
                                                 "Content-Transfer-Encoding: base64\r\n"
                                                 "\r\n";
};

TEST_F(TestMail, test_plain_message)
{
    Mail mail;
    mail.set_from("alice@example.com", "Alice");
    mail.add_to("bob@example.com", "Bob");
    mail.add_to("carol@example.com");
    mail.add_cc("dave@example.com", "Dave");
    mail.add_bcc("eve@example.com");
    mail.set_subject("Hello");
    mail.set_body("Hi Bob");
    mail.set_date(Timestamp("2026/11/09 02:03:04"));
    mail.set_message_id("id1@example.com");

    EXPECT_EQ(encoded(mail),
              std::string(date_line) + "From: Alice <alice@example.com>\r\n"
                  + "To: Bob <bob@example.com>,\r\n carol@example.com\r\n" + "Cc: Dave <dave@example.com>\r\n"
                  + "Message-ID: <id1@example.com>\r\n" + "Subject: Hello\r\n" + "MIME-Version: 1.0\r\n"
                  + text_part
                  // "Hi Bob"
                  + "SGkgQm9i\r\n");
}

TEST_F(TestMail, test_unset_date_and_message_id_are_left_out)
{
    Mail mail;
    mail.set_from("alice@example.com");
    mail.add_to("bob@example.com");

    EXPECT_FALSE(mail.has_date());
    EXPECT_FALSE(mail.has_message_id());
    EXPECT_EQ(
        encoded(mail),
        std::string("From: alice@example.com\r\n") + "To: bob@example.com\r\n" + "MIME-Version: 1.0\r\n" + text_part);
}

TEST_F(TestMail, test_display_names)
{
    Mail mail = dated_mail();
    mail.set_from("alice@example.com", "Doe, John");
    mail.add_to("carol@example.com", "Say \"hi\" \\o/");
    mail.add_to("jerome@example.com", "Jérôme");
    mail.add_cc("dave@example.com", "Dave Smith");

    EXPECT_EQ(encoded(mail),
              std::string(date_line) + "From: \"Doe, John\" <alice@example.com>\r\n"
                  + "To: bob@example.com,\r\n \"Say \\\"hi\\\" \\\\o/\" <carol@example.com>,\r\n"
                  // "Jérôme"
                  + " =?UTF-8?B?SsOpcsO0bWU=?= <jerome@example.com>\r\n" + "Cc: Dave Smith <dave@example.com>\r\n"
                  + "Message-ID: <id1@example.com>\r\n" + "MIME-Version: 1.0\r\n" + text_part);
}

TEST_F(TestMail, test_long_subject_splits_between_characters)
{
    Mail mail = dated_mail();
    std::string subject;
    for (int i = 0; i < 30; ++i)
        subject += "é";
    mail.set_subject(subject);

    // after "Subject: " a 76 char line holds 39 bytes: the 39th would cut the 20th character in half
    EXPECT_EQ(encoded(mail),
              std::string(date_line) + "From: alice@example.com\r\n" + "To: bob@example.com\r\n"
                  + "Message-ID: <id1@example.com>\r\n"
                  + "Subject: =?UTF-8?B?w6nDqcOpw6nDqcOpw6nDqcOpw6nDqcOpw6nDqcOpw6nDqcOpw6k=?=\r\n"
                  + " =?UTF-8?B?w6nDqcOpw6nDqcOpw6nDqcOpw6nDqQ==?=\r\n" + "MIME-Version: 1.0\r\n" + text_part);
}

TEST_F(TestMail, test_long_encoded_name_folds_before_the_address)
{
    Mail mail = dated_mail();
    std::string name;
    for (int i = 0; i < 20; ++i)
        name += "é";
    mail.set_from("alice@example.com", name);

    // the encoded-word fills 74 chars of the From line: the address would push it past 76
    EXPECT_EQ(encoded(mail),
              std::string(date_line) + "From: =?UTF-8?B?w6nDqcOpw6nDqcOpw6nDqcOpw6nDqcOpw6nDqcOpw6nDqcOpw6nDqQ==?=\r\n"
                  + " <alice@example.com>\r\n" + "To: bob@example.com\r\n" + "Message-ID: <id1@example.com>\r\n"
                  + "MIME-Version: 1.0\r\n" + text_part);
}

TEST_F(TestMail, test_attachments_make_a_multipart_message)
{
    Mail mail = dated_mail();
    mail.set_body("Hi Bob");
    std::vector<int8_t> data;
    for (int i = 0; i < 64; ++i)
        data.push_back(static_cast<int8_t>(i));
    mail.add_attachment("data.bin", ArrByteView(data.data(), data.size()));
    mail.add_attachment("Résumé.pdf", ArrByteView(data.data(), 0), "application/pdf");

    EXPECT_EQ(
        encoded(mail),
        std::string(date_line) + "From: alice@example.com\r\n" + "To: bob@example.com\r\n"
            + "Message-ID: <id1@example.com>\r\n" + "MIME-Version: 1.0\r\n"
            + "Content-Type: multipart/mixed; boundary=\"=_mixed_boundary\"\r\n" + "\r\n" + "--=_mixed_boundary\r\n"
            + text_part + "SGkgQm9i\r\n" + "--=_mixed_boundary\r\n" + "Content-Type: application/octet-stream\r\n"
            + "Content-Disposition: attachment; filename=\"data.bin\"\r\n" + "Content-Transfer-Encoding: base64\r\n"
            + "\r\n"
            // bytes 0 to 63: 88 chars of base64 wrapped at 76
            + "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8gISIjJCUmJygpKissLS4vMDEyMzQ1Njc4\r\n" + "OTo7PD0+Pw==\r\n"
            + "--=_mixed_boundary\r\n"
            + "Content-Type: application/pdf\r\n"
            // RFC 2231 percent-encoded utf-8 of "Résumé.pdf"
            + "Content-Disposition: attachment; filename*=UTF-8''R%C3%A9sum%C3%A9.pdf\r\n"
            + "Content-Transfer-Encoding: base64\r\n" + "\r\n" + "--=_mixed_boundary--\r\n");
}

TEST_F(TestMail, test_control_characters_are_refused)
{
    Mail subject = dated_mail();
    subject.set_subject("Hi\r\nBcc: eve@example.com");
    expect_refused(subject, "control character in the subject");

    Mail name = dated_mail();
    name.add_to("carol@example.com", "Carol\n");
    expect_refused(name, "control character in the recipient name");

    Mail sender_name = dated_mail();
    sender_name.set_from("alice@example.com", "Alice\r\nBcc: eve@example.com");
    expect_refused(sender_name, "control character in the sender name");

    Mail message_id = dated_mail();
    message_id.set_message_id("id1@example.com>\r\nBcc: <eve@example.com");
    expect_refused(message_id, "control character in the message id");

    Mail filename = dated_mail();
    filename.add_attachment("a\r\n.bin", ArrByteView());
    expect_refused(filename, "control character in the attachment filename");

    Mail attachment_type = dated_mail();
    attachment_type.add_attachment("a.bin", ArrByteView(), "application/pdf\r\nX-Injected: yes");
    expect_refused(attachment_type, "control character in the attachment content type");

    Mail content_type = dated_mail();
    content_type.set_body("", "text/plain\r\nX-Injected: yes");
    expect_refused(content_type, "control character in the body content type");
}

TEST_F(TestMail, test_addresses_must_be_bare_addr_specs)
{
    const std::vector<std::string> invalid = {
        "",
        "bob",
        "@example.com",
        "bob@",
        "bob@example.com, mallory@example.com",
        "bob@example.com> NOTIFY=SUCCESS",
        "bob@example.com\r\nDATA",
        "bób@example.com",
    };

    for (const std::string & address : invalid)
    {
        Mail sender = dated_mail();
        sender.set_from(address);
        expect_refused(sender, address.empty() ? "mail has no sender" : "invalid sender address");

        Mail to = dated_mail();
        to.add_to(address);
        expect_refused(to, "invalid recipient address");

        Mail bcc = dated_mail();
        bcc.add_bcc(address);
        expect_refused(bcc, "invalid recipient address");
    }
}

TEST_F(TestMail, test_header_line_over_998_octets_is_refused)
{
    Mail mail = dated_mail();
    mail.set_subject(std::string(990, 'a'));

    expect_refused(mail, "header line longer than 998 octets");
}

TEST_F(TestMail, test_sender_and_recipient_are_required)
{
    Mail no_sender;
    no_sender.add_to("bob@example.com");
    expect_refused(no_sender, "mail has no sender");

    Mail no_recipient;
    no_recipient.set_from("alice@example.com");
    expect_refused(no_recipient, "mail has no recipient");

    Mail bcc_only;
    bcc_only.set_from("alice@example.com");
    bcc_only.add_bcc("eve@example.com");
    EXPECT_TRUE(bcc_only.encode().has_value());
}

TEST_F(TestMail, test_recipients_order)
{
    Mail mail;
    mail.add_bcc("eve@example.com");
    mail.add_cc("dave@example.com", "Dave");
    mail.add_to("bob@example.com", "Bob");
    mail.add_to("carol@example.com");

    EXPECT_EQ(
        mail.recipients(),
        (std::vector<std::string> {"bob@example.com", "carol@example.com", "dave@example.com", "eve@example.com"}));
}

} // namespace test
