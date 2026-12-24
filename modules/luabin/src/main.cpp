#include <unistd.h>

#include <iostream>
#include <optional>
#include <string>
#include <string_view>

#include <fmt/format.h>
#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>

#include <sihd/lua.hpp>
#include <sihd/sys/console.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/tui/CliComponent.hpp>
#include <sihd/util/build.hpp>

#include "Completer.hpp"

using namespace sihd::util;
using namespace sihd::lua;

#define PROMPT "$> "

namespace
{

void run_line(Vm & vm, const std::string & str)
{
    try
    {
        if (auto res = vm.do_string(str); !res)
            std::cerr << fmt::format("{} (code = {})\n", res.error().message, (int)res.error().code);
    }
    catch (const std::exception & e)
    {
        std::cerr << e.what() << std::endl;
    }
}

// Order matters: a derived class needs its base registered first.
void load_available_apis(Vm & vm)
{
#if SIHD_LUA_WITH_UTIL
    LuaUtilApi::load_all(vm);
#endif
#if SIHD_LUA_WITH_SYS
    LuaSysApi::load_all(vm);
#endif
#if SIHD_LUA_WITH_JSON
    LuaJsonApi::load_all(vm);
#endif
#if SIHD_LUA_WITH_CORE
    LuaCoreApi::load(vm);
#endif
#if SIHD_LUA_WITH_SYS && SIHD_LUA_WITH_CORE
    LuaSysApi::load_devices(vm);
#endif
#if SIHD_LUA_WITH_CSV
    LuaCsvApi::load_all(vm);
#endif
#if SIHD_LUA_WITH_ZIP
    LuaZipApi::load_all(vm);
#endif
#if SIHD_LUA_WITH_ZLIB
    LuaZlibApi::load_all(vm);
#endif
#if SIHD_LUA_WITH_NET
    LuaNetApi::load_all(vm);
#endif
#if SIHD_LUA_WITH_WIFI
    LuaWifiApi::load_all(vm);
#endif
#if SIHD_LUA_WITH_GPS
    LuaGpsApi::load_all(vm);
#endif
#if SIHD_LUA_WITH_BT
    LuaBtApi::load_all(vm);
#endif
#if SIHD_LUA_WITH_HTTP
    LuaHttpApi::load_all(vm);
#endif
}

void run_input(Vm & vm)
{
    std::string line;
    std::cout << PROMPT;
    while (std::getline(std::cin, line))
    {
        run_line(vm, line);
        std::cout << PROMPT;
    }
    std::cout << std::endl;
}

// the terminal belongs to the script: the line it was typed on is printed again, without the menu
void run_typed_line(Vm & vm, std::string_view line, int drawn_rows)
{
    if (auto vt = sihd::sys::console::enable_vt(STDOUT_FILENO); !vt)
        std::cerr << vt.error().message << std::endl;
    std::cout << "\r\x1b[J" << PROMPT << line << std::endl;

    run_line(vm, std::string(line));

    // a full row of spaces only wraps after an unfinished line, which the prompt would overwrite
    if (const auto size = sihd::sys::console::size(STDOUT_FILENO); size && size->cols > 0)
        std::cout << std::string(size->cols, ' ') << "\r\x1b[K";
    // the next frame starts as many rows above the cursor as the last one had
    if (drawn_rows > 1)
        std::cout << std::string(drawn_rows - 1, '\n') << fmt::format("\x1b[{}A", drawn_rows - 1);
    std::cout << std::flush;
}

void run_prompt(Vm & vm)
{
    const sihd::luabin::Completer completer(vm);
    // a screen fitting its content clears the terminal when the menu closes
    auto screen = ftxui::ScreenInteractive::TerminalOutput();
    screen.TrackMouse(false);
    // Ctrl-C drops the typed line, and still stops a running script
    screen.ForceHandleCtrlC(false);
    // on windows ftxui leaves Ctrl-C a signal, which ends the interpreter
    std::optional<sihd::sys::console::RawMode> raw_mode;
    if constexpr (build::is_windows)
        raw_mode.emplace(STDIN_FILENO);

    ftxui::Component prompt = sihd::tui::CliComponent(
        [&](sihd::tui::Cli *, std::string_view line) {
            screen.WithRestoredIO([&] {
                raw_mode.reset();
                run_typed_line(vm, line, screen.dimy());
                if constexpr (build::is_windows)
                    raw_mode.emplace(STDIN_FILENO);
            })();
        },
        {
            .prompt = PROMPT,
            .placeholder = "",
            .complete = [&completer](std::string_view line) { return completer.complete(line); },
            .show_output = false,
        });
    auto & cli = dynamic_cast<sihd::tui::Cli &>(*prompt);

    screen.Loop(ftxui::CatchEvent(prompt, [&](const ftxui::Event & event) {
        if (event == ftxui::Event::CtrlC)
        {
            cli.clear_input();
            return true;
        }
        if (event == ftxui::Event::CtrlD && cli.input().empty())
        {
            screen.Exit();
            return true;
        }
        return false;
    }));
}

} // namespace

int main(void)
{
    Vm vm;

    load_available_apis(vm);

#if SIHD_LUA_WITH_SYS
    // sihd.dir is registered by the sys binding
    run_line(vm, "package.path = sihd.dir .. '/etc/sihd/lua/?.lua;' .. package.path");
    run_line(vm, "require 'luabin.preload'");
#endif

    // a browser has no terminal to draw on
    const bool has_terminal = sihd::sys::os::is_tty(STDIN_FILENO) && sihd::sys::os::is_tty(STDOUT_FILENO);
    if (has_terminal && !build::is_emscripten)
        run_prompt(vm);
    else
        run_input(vm);
    return 0;
}
