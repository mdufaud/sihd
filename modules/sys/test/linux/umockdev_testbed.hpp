#ifndef __SIHD_SYS_TEST_UMOCKDEV_TESTBED_HPP__
#define __SIHD_SYS_TEST_UMOCKDEV_TESTBED_HPP__

#include <umockdev.h>

namespace test
{

// nullptr outside umockdev-wrapper
inline UMockdevTestbed *make_testbed()
{
    UMockdevTestbed *testbed = umockdev_testbed_new();
    // true only once a testbed redirects /sys, and cached: asked after the testbed exists
    if (umockdev_in_mock_environment())
        return testbed;
    g_object_unref(testbed);
    return nullptr;
}

} // namespace test

#endif
