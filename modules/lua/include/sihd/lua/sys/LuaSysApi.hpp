#ifndef __SIHD_LUA_LUASYSAPI_HPP__
#define __SIHD_LUA_LUASYSAPI_HPP__

#include <mutex>
#include <queue>

// clang-format off
#include <sihd/lua/Vm.hpp>
// clang-format on
#include <sihd/lua/util/LuaUtilApi.hpp>
#include <sihd/sys/Process.hpp>

namespace sihd::lua
{

class LuaSysApi
{
    public:
        static void load_all(Vm & vm);

        static void load_base(Vm & vm);
        static void load_tools(Vm & vm);
        static void load_files(Vm & vm);
        static void load_process(Vm & vm);
        // derive from core Device, not part of load_all: core must be loaded first
        static void load_devices(Vm & vm);

        /**
         * Thread-safe callback for Process stdout/stderr
         * Data is queued and must be flushed from the Lua thread via flush()
         */
        class LuaProcessCallback
        {
            public:
                LuaProcessCallback(luabridge::LuaRef callback);
                ~LuaProcessCallback();

                // Called from Process reader thread - thread-safe
                void operator()(std::string_view data);

                void flush();

                bool has_pending() const;

            private:
                LuaUtilApi::LuaCallback _callback;
                std::queue<std::string> _queue;
                mutable std::mutex _mutex;
        };

    private:
        LuaSysApi() = delete;
        ~LuaSysApi() = delete;
};

} // namespace sihd::lua

#endif
