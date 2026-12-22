#ifndef __SIHD_LUA_TEST_LUA_FIXTURE_HPP__
#define __SIHD_LUA_TEST_LUA_FIXTURE_HPP__

#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <sihd/lua/Vm.hpp>
#include <sihd/util/Logger.hpp>

namespace test
{

inline void bound_child_process(std::chrono::seconds limit = std::chrono::seconds(10))
{
    std::thread([limit] {
        std::this_thread::sleep_for(limit);
        std::_Exit(2);
    }).detach();
}

class LuaFixture: public ::testing::Test
{
    protected:
        LuaFixture() { sihd::util::LoggerManager::stream(); }

        ~LuaFixture() override { sihd::util::LoggerManager::clear_loggers(); }

        void SetUp() override
        {
            _vm.new_state();
            ASSERT_NE(_vm.lua_state(), nullptr);
        }

        void TearDown() override { _vm.close_state(); }

        void do_script(const std::string & path)
        {
            auto res = _vm.do_file(path);
            ASSERT_TRUE(res) << res.error().message;
        }

        void expect_script_passes_in_child([[maybe_unused]] const std::string & path)
        {
#if GTEST_HAS_DEATH_TEST
            GTEST_FLAG_SET(death_test_style, "threadsafe");
            EXPECT_EXIT(this->run_script_and_exit(path), testing::ExitedWithCode(EXIT_SUCCESS), "");
#else
            GTEST_SKIP() << "no death test on this platform";
#endif
        }

        [[noreturn]] void run_script_and_exit(const std::string & path)
        {
            bound_child_process();
            auto res = _vm.do_file(path);
            if (!res)
                fmt::print(stderr, "{}\n", res.error().message);
            std::_Exit(res ? EXIT_SUCCESS : EXIT_FAILURE);
        }

        sihd::lua::Vm _vm;
};

} // namespace test

#endif
