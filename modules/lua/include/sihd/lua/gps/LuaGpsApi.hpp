#ifndef __SIHD_LUA_LUAGPSAPI_HPP__
#define __SIHD_LUA_LUAGPSAPI_HPP__

// clang-format off
#include <sihd/lua/Vm.hpp>
// clang-format on

#include <sihd/gps/Fix.hpp>

template <>
struct luabridge::Stack<sihd::gps::Fix::Mode>: luabridge::Enum<sihd::gps::Fix::Mode,
                                                               sihd::gps::Fix::Mode::none,
                                                               sihd::gps::Fix::Mode::fix_2d,
                                                               sihd::gps::Fix::Mode::fix_3d>
{
};

namespace sihd::lua
{

class LuaGpsApi
{
    public:
        static void load_all(Vm & vm);

        static void load_base(Vm & vm);

    private:
        LuaGpsApi() = delete;
        ~LuaGpsApi() = delete;
};

} // namespace sihd::lua

#endif
