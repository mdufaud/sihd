#include <gtest/gtest.h>

#include <sihd/sys/Process.hpp>
#include <sihd/sys/SharedMemory.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/ansi.hpp>
#include <sihd/util/build.hpp>

#include "test_helper.hpp"

struct shmbuf
{
        int data[2];
};

namespace test
{
SIHD_NEW_LOGGER("test");
using namespace sihd::util;
using namespace sihd::sys;

class TestSharedMemory: public ::testing::Test
{
    protected:
        TestSharedMemory() { LoggerManager::stream(); }

        virtual ~TestSharedMemory() { LoggerManager::clear_loggers(); }

        virtual void SetUp()
        {
            if constexpr (!SharedMemory::supported)
            {
                GTEST_SKIP() << "shared memory (shm_open) not supported on this platform";
            }
        }

        virtual void TearDown() {}
};

TEST_F(TestSharedMemory, test_sharedmemory)
{
    SharedMemory first;
    ASSERT_TRUE(first.create("/id", sizeof(shmbuf)));
    SharedMemory mem(std::move(first));
    ASSERT_NE(mem.data(), nullptr);
    EXPECT_TRUE(mem.creator());

    struct shmbuf *shmp = (struct shmbuf *)mem.data();
    shmp->data[0] = 42;
    shmp->data[1] = 24;

    Process proc({helper_path(), "shm", "/id"});
    (void)proc.execute();
    (void)proc.wait_any();

    EXPECT_TRUE(proc.return_code() & (1 << 1));
    EXPECT_TRUE(proc.return_code() & (1 << 2));

    EXPECT_EQ(shmp->data[0], 7);
    EXPECT_EQ(shmp->data[1], 8);

    EXPECT_TRUE(mem.clear());
}

TEST_F(TestSharedMemory, test_sharedmemory_failed_create_leaves_no_object)
{
    SharedMemory failed;
    ASSERT_FALSE(failed.create("/sihd_failed_create", 0).has_value());

    SharedMemory created;
    EXPECT_TRUE(created.create("/sihd_failed_create", sizeof(shmbuf)).has_value());
}

TEST_F(TestSharedMemory, test_sharedmemory_attach_refuses_a_larger_size)
{
    SharedMemory creator;
    ASSERT_TRUE(creator.create("/sihd_attach_size", 16));

    SharedMemory reader;
    auto attached = reader.attach("/sihd_attach_size", 1024 * 1024);
    ASSERT_FALSE(attached.has_value());
    EXPECT_EQ(attached.error().code, ErrorCode::invalid_argument);

    SharedMemory exact;
    ASSERT_TRUE(exact.attach("/sihd_attach_size", 16));
    EXPECT_NE(exact.data(), nullptr);
}

TEST_F(TestSharedMemory, test_sharedmemory_create_refuses_an_existing_id)
{
    SharedMemory first;
    ASSERT_TRUE(first.create("/sihd_create_twice", 16));

    SharedMemory second;
    auto created = second.create("/sihd_create_twice", 16);
    ASSERT_FALSE(created.has_value());
    EXPECT_EQ(created.error().code, ErrorCode::already_exists);
}

} // namespace test
