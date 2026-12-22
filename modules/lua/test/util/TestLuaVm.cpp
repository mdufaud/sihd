#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <sihd/lua/LuaGil.hpp>
#include <sihd/lua/checked.hpp>
#include <sihd/util/Waitable.hpp>

#include "../lua_fixture.hpp"

namespace test
{
using namespace sihd::util;

namespace
{

struct FileCloser
{
        void operator()(std::FILE *file) const { std::fclose(file); }
};

} // namespace

class TestLuaVm: public LuaFixture
{
};

TEST_F(TestLuaVm, test_luavm_print_stack)
{
    lua_State *state = _vm.lua_state();
    lua_pushinteger(state, 42);
    lua_pushstring(state, "hello");
    lua_pushboolean(state, 1);
    std::unique_ptr<std::FILE, FileCloser> output(std::tmpfile());
    ASSERT_NE(output, nullptr);

    _vm.print_stack(2, output.get());

    std::rewind(output.get());
    std::string printed(256, '\0');
    printed.resize(std::fread(printed.data(), 1, printed.size(), output.get()));
    const std::string expected = fmt::format("lua stack {} (2):\nstack[1]:\t42 (number)\nstack[2]:\thello (string)\n",
                                             static_cast<void *>(state));
    EXPECT_EQ(printed, expected);
}

TEST_F(TestLuaVm, test_luavm_plain_error_with_error_class_registered)
{
    lua_State *state = _vm.lua_state();
    sihd::lua::push_error(state, Error(ErrorCode::unknown, "registers the class"));
    lua_pop(state, 1);

    auto ran = _vm.do_string("error('plain', 0)");

    ASSERT_FALSE(ran.has_value());
    EXPECT_EQ(ran.error().message, "plain");
}

TEST_F(TestLuaVm, test_luavm_do_string_reads_past_a_nul_byte)
{
    // two lua statements separated by one NUL byte
    const std::string script("x = 1\0x = 2", 11);

    auto ran = _vm.do_string(script);

    EXPECT_FALSE(ran.has_value());
}

TEST_F(TestLuaVm, test_luavm_close_state_waits_for_the_lua_lock)
{
#if GTEST_HAS_DEATH_TEST
    GTEST_FLAG_SET(death_test_style, "threadsafe");

    EXPECT_EXIT(
        {
            bound_child_process();
            Waitable waitable;
            bool closed = false;
            std::thread closer;

            {
                sihd::lua::LuaGilGuard lock(_vm.lua_state());
                closer = std::thread([&] {
                    _vm.close_state();
                    auto guard = waitable.guard();
                    closed = true;
                    waitable.notify_all();
                });
                const bool closed_while_locked = waitable.wait_for(std::chrono::milliseconds(500),
                                                                   [&] { return closed; });
                if (closed_while_locked)
                    std::_Exit(EXIT_FAILURE);
            }

            closer.join();
            std::_Exit(EXIT_SUCCESS);
        },
        testing::ExitedWithCode(EXIT_SUCCESS),
        "");
#else
    GTEST_SKIP() << "no death test on this platform";
#endif
}

} // namespace test
