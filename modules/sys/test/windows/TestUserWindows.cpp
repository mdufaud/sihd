#include <windows.h>

#include <gtest/gtest.h>

#include <sihd/sys/user.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>

namespace test
{
using namespace sihd::util;
using namespace sihd::sys;

class TestUserWindows: public ::testing::Test
{
    protected:
        TestUserWindows() { LoggerManager::stream(); }

        virtual ~TestUserWindows() { LoggerManager::clear_loggers(); }
};

TEST_F(TestUserWindows, test_anonymous_impersonation_is_not_the_process_identity)
{
    const user::UserId process_user = user::effective_user();
    ASSERT_TRUE(process_user.valid());
    ASSERT_TRUE(ImpersonateSelf(SecurityAnonymous));
    Defer revert([] { RevertToSelf(); });

    EXPECT_NE(user::effective_user(), process_user);
    EXPECT_FALSE(user::is_root());
}

TEST_F(TestUserWindows, test_account_lookup_checks_the_account_kind)
{
    // S-1-1-0: the Everyone group, its name is localized
    const auto everyone = user::GroupId::from_string("S-1-1-0");
    ASSERT_TRUE(everyone.has_value());
    const auto group_name = user::name_of(*everyone);
    ASSERT_TRUE(group_name.has_value());
    const auto user_name = user::name();
    ASSERT_TRUE(user_name.has_value());

    EXPECT_FALSE(user::user_id_of(*group_name).has_value());
    EXPECT_FALSE(user::group_id_of(*user_name).has_value());
}

} // namespace test
