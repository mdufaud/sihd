#include <gtest/gtest.h>

#include <sihd/ssh/SshKey.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>

#include "ssh_test_helpers.hpp"

namespace test
{
SIHD_LOGGER;
using namespace sihd::ssh;
using namespace sihd::sys;
using namespace sihd::util;

class TestSshKey: public ::testing::Test
{
    protected:
        TestSshKey() { LoggerManager::stream(); }

        virtual ~TestSshKey() { LoggerManager::clear_loggers(); }
};

TEST_F(TestSshKey, test_sshkey_private_is_equal)
{
    SshKey client_private;
    SshKey client_private_copy;
    SshKey host_private;
    ASSERT_TRUE(client_private.import_privkey_file(CLIENT_KEY_PATH).has_value());
    ASSERT_TRUE(client_private_copy.import_privkey_file(CLIENT_KEY_PATH).has_value());
    ASSERT_TRUE(host_private.import_privkey_file(HOST_KEY_PATH).has_value());

    EXPECT_TRUE(client_private.is_equal(client_private_copy));
    EXPECT_FALSE(client_private.is_equal(host_private));
}

TEST_F(TestSshKey, test_sshkey_public_is_equal)
{
    SshKey client_public;
    SshKey client_public_copy;
    SshKey host_public;
    ASSERT_TRUE(client_public.import_pubkey_file(CLIENT_PUBKEY_PATH).has_value());
    ASSERT_TRUE(client_public_copy.import_pubkey_file(CLIENT_PUBKEY_PATH).has_value());
    ASSERT_TRUE(host_public.import_pubkey_file(HOST_PUBKEY_PATH).has_value());

    EXPECT_TRUE(client_public.is_equal(client_public_copy));
    EXPECT_FALSE(client_public.is_equal(host_public));
}

TEST_F(TestSshKey, test_sshkey_ecdsa_type_names_its_curve)
{
    SshKey key;
    ASSERT_TRUE(key.generate(KeyType::EcdsaP384, 384).has_value());

    EXPECT_EQ(key.type(), KeyType::EcdsaP384);
    EXPECT_STREQ(SshKey::type_str(KeyType::EcdsaP384), "ecdsa-sha2-nistp384");
    EXPECT_EQ(SshKey::type_from_name("ecdsa-sha2-nistp256"), KeyType::EcdsaP256);
    EXPECT_EQ(SshKey::type_from_name("ecdsa-sha2-nistp521"), KeyType::EcdsaP521);
}

TEST_F(TestSshKey, test_sshkey_exported_private_key_is_owner_only)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "permission bits are not posix on windows";

    const TmpDir tmp_dir;
    const std::string new_path = fs::combine(tmp_dir.path(), "new_key");
    const std::string existing_path = fs::combine(tmp_dir.path(), "existing_key");
    ASSERT_TRUE(fs::write(existing_path, "old").has_value());
    ASSERT_TRUE(fs::permission_set(existing_path, 0644).has_value());
    SshKey key;
    ASSERT_TRUE(key.generate(KeyType::EcdsaP256, 256).has_value());

    ASSERT_TRUE(key.export_privkey_file(new_path.c_str(), nullptr).has_value());
    ASSERT_TRUE(key.export_privkey_file(existing_path.c_str(), nullptr).has_value());

    EXPECT_EQ(fs::permission_get(new_path), 0600U);
    EXPECT_EQ(fs::permission_get(existing_path), 0600U);
    SshKey reread;
    ASSERT_TRUE(reread.import_privkey_file(new_path.c_str()).has_value());
    EXPECT_TRUE(reread.is_equal(key));
}

} // namespace test
