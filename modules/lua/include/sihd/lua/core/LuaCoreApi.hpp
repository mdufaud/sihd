#ifndef __SIHD_LUA_LUACOREAPI_HPP__
#define __SIHD_LUA_LUACOREAPI_HPP__

#include <map>
#include <memory>
#include <mutex>

// clang-format off
#include <sihd/lua/Vm.hpp>
// clang-format on
#include <sihd/core/Channel.hpp>
#include <sihd/lua/util/LuaUtilApi.hpp>
#include <sihd/util/Runnable.hpp>

namespace sihd::lua
{

class LuaCoreApi
{
    public:
        static void load(Vm & vm);
        static void unload(Vm & vm);

        class LuaChannelHandler: public sihd::util::IHandler<sihd::core::Channel *>
        {
            public:
                LuaChannelHandler(lua_State *state);
                ~LuaChannelHandler();

                void handle(sihd::core::Channel *c) override;

                void add_channel_obs(sihd::core::Channel *c, lua_State *state, luabridge::LuaRef ref);
                void remove_channel_obs(sihd::core::Channel *c);
                // releases every function, the handler stays: channels may still point to it
                void retire();

            protected:
                bool handle_channel_thread();

            private:
                std::map<sihd::core::Channel *, std::shared_ptr<LuaUtilApi::LuaObserverSlot>> _map_handler;
                std::mutex _mutex_map;
        };

        static LuaChannelHandler *get_handler(lua_State *state);

    protected:

    private:
        LuaCoreApi() = default;
        virtual ~LuaCoreApi() = default;
};

} // namespace sihd::lua

#endif