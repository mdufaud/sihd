#include <atomic>
#include <iostream>
#include <thread>

#include <gtest/gtest.h>

#include <sihd/core/Core.hpp>
#include <sihd/lua/Vm.hpp>
#include <sihd/lua/core/LuaCoreApi.hpp>
#include <sihd/lua/util/LuaUtilApi.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/ansi.hpp>

#include "../lua_fixture.hpp"

namespace test
{
SIHD_LOGGER;
using namespace sihd::lua;
using namespace sihd::util;
class TestLuaCoreApi: public test::LuaFixture
{
};

TEST_F(TestLuaCoreApi, test_luacoreapi_channel)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);
    this->do_script("test/core/lua/test_channel.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_observer)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);
    this->do_script("test/core/lua/test_observer.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_errors)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);
    this->do_script("test/core/lua/test_channel_errors.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_channel_waiter)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);
    this->do_script("test/core/lua/test_channel_waiter.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_devices)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);
    this->do_script("test/core/lua/test_devices.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_node_types)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);
    this->do_script("test/core/lua/test_node_types.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_devpulsation)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);
    this->do_script("test/core/lua/test_devpulsation.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_observer_threads)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);

    sihd::core::Core service("service");
    ASSERT_TRUE(service.init());
    std::atomic<bool> running = true;
    std::thread toggler([&] {
        while (running)
        {
            service.start();
            service.stop();
        }
    });
    _vm.set_ref("service", &service);
    this->do_script("test/core/lua/test_observer_threads.lua");
    running = false;
    toggler.join();
}

TEST_F(TestLuaCoreApi, test_luacoreapi_observer_coroutine_survives_gc)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);

    this->expect_script_passes_in_child("test/core/lua/test_observer_gc.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_second_set_observer_replaces_the_first)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);

    this->expect_script_passes_in_child("test/core/lua/test_observer_replace.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_observer_can_remove_itself)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);

    this->expect_script_passes_in_child("test/core/lua/test_observer_self_remove.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_stop_does_not_deadlock_with_an_observer)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);

    this->expect_script_passes_in_child("test/core/lua/test_stop_with_observer.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_channel_waiter_keeps_its_channel_alive)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);

    this->expect_script_passes_in_child("test/core/lua/test_channel_waiter_lifetime.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_channel_waiter_observes_another_channel)
{
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);

    this->expect_script_passes_in_child("test/core/lua/test_channel_waiter_observe.lua");
}

TEST_F(TestLuaCoreApi, test_luacoreapi_exit_with_a_registered_observer)
{
#if GTEST_HAS_DEATH_TEST
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    LuaUtilApi::load_base(_vm);
    LuaUtilApi::load_tools(_vm);
    LuaCoreApi::load(_vm);

    EXPECT_EXIT(
        {
            bound_child_process();
            auto res = _vm.do_string("channel = sihd.core.Channel('channel', 'int', 1, nil) "
                                     "channel:set_observer(function() end)");
            if (!res)
                std::_Exit(EXIT_FAILURE);
            _vm.close_state();
            std::exit(EXIT_SUCCESS);
        },
        testing::ExitedWithCode(EXIT_SUCCESS),
        "");
#else
    GTEST_SKIP() << "no death test on this platform";
#endif
}

} // namespace test