#include <gtest/gtest.h>

#if !defined(__SIHD_WINDOWS__)
# include <fcntl.h>
# include <unistd.h>

# include <cstdlib>
#endif

#include <sihd/lua/Vm.hpp>
#include <sihd/lua/core/LuaCoreApi.hpp>
#include <sihd/lua/gps/LuaGpsApi.hpp>
#include <sihd/lua/net/LuaNetApi.hpp>
#include <sihd/lua/sys/LuaSysApi.hpp>
#include <sihd/lua/util/LuaUtilApi.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>

#include "../lua_fixture.hpp"

namespace test
{
SIHD_NEW_LOGGER("test");
using namespace sihd::util;
using namespace sihd::lua;
class TestLuaGpsApi: public test::LuaFixture
{
    protected:
        void load_apis()
        {
            LuaUtilApi::load_base(_vm);
            LuaUtilApi::load_tools(_vm);
            LuaCoreApi::load(_vm);
            LuaSysApi::load_devices(_vm);
            LuaNetApi::load_base(_vm);
            LuaGpsApi::load_base(_vm);
        }
};

TEST_F(TestLuaGpsApi, test_luagps_nmea)
{
    this->load_apis();
    this->do_script("test/gps/lua/test_nmea.lua");
}

TEST_F(TestLuaGpsApi, test_luagps_devices)
{
    this->load_apis();
    this->do_script("test/gps/lua/test_devices.lua");
}

TEST_F(TestLuaGpsApi, test_luagps_gpsd_running)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "the script serves gpsd on a unix socket";

    this->load_apis();
    this->do_script("test/gps/lua/test_gpsd.lua");
}

TEST_F(TestLuaGpsApi, test_luagps_serial_running)
{
#if defined(__SIHD_WINDOWS__)
    GTEST_SKIP() << "the script opens a pseudo terminal";
#else
    const int device = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    ASSERT_NE(device, -1);
    ASSERT_EQ(grantpt(device), 0);
    ASSERT_EQ(unlockpt(device), 0);
    const char *path = ptsname(device);
    ASSERT_NE(path, nullptr);

    this->load_apis();
    ASSERT_TRUE(luabridge::setGlobal(_vm.lua_state(), path, "serial_path"));
    this->do_script("test/gps/lua/test_serial.lua");
    ::close(device);
#endif
}

} // namespace test
