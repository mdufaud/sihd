#ifndef __SIHD_LUABIN_COMPLETER_HPP__
#define __SIHD_LUABIN_COMPLETER_HPP__

#include <string_view>

#include <sihd/lua/Vm.hpp>
#include <sihd/tui/CliComponent.hpp>

namespace sihd::luabin
{

class Completer
{
    public:
        explicit Completer(lua::Vm & vm);

        // what the word at the end of the line can become: never runs Lua code
        tui::Completion complete(std::string_view line) const;

    private:
        lua::Vm & _vm;
};

} // namespace sihd::luabin

#endif
