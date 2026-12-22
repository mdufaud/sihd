#ifndef __SIHD_UTIL_TEST_HELPER_HPP__
#define __SIHD_UTIL_TEST_HELPER_HPP__

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace test
{

inline bool is_run_by_valgrind()
{
    const char *ldpreload = std::getenv("LD_PRELOAD");
    return ldpreload != nullptr
           && (std::strstr(ldpreload, "/valgrind/") != nullptr || std::strstr(ldpreload, "/vgpreload") != nullptr);
}

inline void bound_child_process(std::chrono::seconds limit = std::chrono::seconds(10))
{
    std::thread([limit] {
        std::this_thread::sleep_for(limit);
        std::_Exit(2);
    }).detach();
}

} // namespace test

#endif
