#include <aclapi.h>
#include <windows.h>

#include <array>
#include <string>

#include <gtest/gtest.h>

#include <sihd/sys/MessageQueue.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/time.hpp>

using enum sihd::util::ErrorCode;

namespace test
{
using namespace sihd::util;
using namespace sihd::sys;

class TestMessageQueueWindows: public ::testing::Test
{
    protected:
        TestMessageQueueWindows() { LoggerManager::stream(); }

        virtual ~TestMessageQueueWindows() { LoggerManager::clear_loggers(); }

        static std::string queue_name(std::string_view suffix)
        {
            return "sihd_mqw_" + std::to_string(static_cast<int>(os::pid())) + std::string(suffix);
        }

        static std::string pipe_path(const std::string & name) { return "\\\\.\\pipe\\" + name; }
};

TEST_F(TestMessageQueueWindows, test_default_mode_grants_no_access_to_others)
{
    if (os::is_run_by_wine())
        GTEST_SKIP() << "wine reports no access list on pipes";
    const std::string name = queue_name("_acl");
    MessageQueue queue;
    ASSERT_TRUE(queue.create(name, 2, 16).has_value());
    HANDLE client = CreateFileA(pipe_path(name).c_str(), READ_CONTROL, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(client, INVALID_HANDLE_VALUE);
    Defer close_client([client] { CloseHandle(client); });

    PACL access_list = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    ASSERT_EQ(GetSecurityInfo(client,
                              SE_KERNEL_OBJECT,
                              DACL_SECURITY_INFORMATION,
                              nullptr,
                              nullptr,
                              &access_list,
                              nullptr,
                              &descriptor),
              static_cast<DWORD>(ERROR_SUCCESS));
    Defer free_descriptor([descriptor] { LocalFree(descriptor); });

    ASSERT_NE(access_list, nullptr);
    for (DWORD index = 0; index < access_list->AceCount; ++index)
    {
        void *entry = nullptr;
        ASSERT_TRUE(GetAce(access_list, index, &entry));
        ACCESS_ALLOWED_ACE *allowed = static_cast<ACCESS_ALLOWED_ACE *>(entry);
        if (allowed->Header.AceType != ACCESS_ALLOWED_ACE_TYPE)
            continue;
        PSID trustee = &allowed->SidStart;
        EXPECT_FALSE(IsWellKnownSid(trustee, WinWorldSid));
        EXPECT_FALSE(IsWellKnownSid(trustee, WinAnonymousSid));
    }
}

TEST_F(TestMessageQueueWindows, test_open_does_not_let_the_server_impersonate)
{
    if (os::is_run_by_wine())
        GTEST_SKIP() << "wine ignores the impersonation level asked by a pipe client";
    const std::string name = queue_name("_squat");
    HANDLE server = CreateNamedPipeA(pipe_path(name).c_str(),
                                     PIPE_ACCESS_DUPLEX,
                                     PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                                     1,
                                     4096,
                                     4096,
                                     0,
                                     nullptr);
    ASSERT_NE(server, INVALID_HANDLE_VALUE);
    Defer close_server([server] { CloseHandle(server); });
    MessageQueue client;
    ASSERT_TRUE(client.open(name).has_value());

    // impersonation needs one read on the pipe first
    ASSERT_TRUE(client.send("x").has_value());
    std::array<char, 8> buffer {};
    DWORD read_size = 0;
    ASSERT_TRUE(ReadFile(server, buffer.data(), static_cast<DWORD>(buffer.size()), &read_size, nullptr));
    ASSERT_TRUE(ImpersonateNamedPipeClient(server));
    Defer revert([] { RevertToSelf(); });
    HANDLE token = nullptr;
    ASSERT_TRUE(OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token));
    Defer close_token([token] { CloseHandle(token); });

    SECURITY_IMPERSONATION_LEVEL level = SecurityAnonymous;
    DWORD level_size = 0;
    ASSERT_TRUE(GetTokenInformation(token, TokenImpersonationLevel, &level, sizeof(level), &level_size));
    EXPECT_EQ(level, SecurityIdentification);
}

TEST_F(TestMessageQueueWindows, test_send_over_max_message_size_fails)
{
    const std::string name = queue_name("_size");
    MessageQueue queue;
    ASSERT_TRUE(queue.create(name, 4, 16).has_value());
    MessageQueue peer;
    ASSERT_TRUE(peer.open(name).has_value());

    const std::string oversized(32, 'y');
    const auto sent = queue.timed_send(oversized, Duration(time::sec(1)));

    ASSERT_FALSE(sent.has_value());
    EXPECT_EQ(sent.error().code, overflow);
}

} // namespace test
