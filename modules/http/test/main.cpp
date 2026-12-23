#include <test_watchdog.hpp>

#include <gtest/gtest.h>

// each lws context drops the unused openssl locks of the one before it, enable_lws_tls keeps a first one forever
extern "C" const char *__lsan_default_suppressions()
{
    return "leak:lws_context_init_ssl_library\n";
}

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    test::install_test_watchdog();
    return RUN_ALL_TESTS();
}
