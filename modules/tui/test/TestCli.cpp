#include <string>
#include <string_view>
#include <vector>

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <gtest/gtest.h>

#include <sihd/sys/console.hpp>
#include <sihd/tui/CliComponent.hpp>
#include <sihd/util/Logger.hpp>

#include "render_helper.hpp"

namespace test
{

SIHD_LOGGER;

using namespace sihd::util;
using namespace sihd::tui;
using namespace ftxui;

class TestCli: public ::testing::Test
{
    protected:
        TestCli() = default;
        virtual ~TestCli() = default;
        virtual void SetUp() {}
        virtual void TearDown() {}

        void make_cli(CliOptions && options)
        {
            _component = CliComponent([this](Cli *, std::string_view line) { _submitted.emplace_back(line); },
                                      std::move(options));
            _cli = dynamic_cast<Cli *>(_component.get());
            ASSERT_NE(_cli, nullptr);
        }

        void type(std::string_view text)
        {
            for (const char c : text)
                _component->OnEvent(Event::Character(c));
        }

        void press(const std::vector<Event> & events)
        {
            for (const Event & event : events)
                _component->OnEvent(event);
        }

        std::vector<std::string> render(int width, int height)
        {
            return render_lines(_component->Render(), width, height);
        }

        int cursor_column()
        {
            ftxui::Screen screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(20), ftxui::Dimension::Fixed(4));
            ftxui::Render(screen, _component->Render());
            return screen.cursor().x;
        }

        ftxui::Component _component;
        Cli *_cli = nullptr;
        std::vector<std::string> _submitted;
};

using Lines = std::vector<std::string>;

TEST_F(TestCli, test_tui_cli_completion_map)
{
    make_cli({.completions = {{"get", {"name", "status"}}, {"set", {"name"}}, {"show", {"stats", "status"}}}});

    type("g");
    press({Event::Tab});
    EXPECT_EQ(_cli->input(), "get");

    type(" n");
    press({Event::Tab});
    EXPECT_EQ(_cli->input(), "get name");

    press({Event::Return});
    EXPECT_EQ(_submitted, (Lines {"get name"}));
    EXPECT_EQ(_cli->input(), "");

    type("show ");
    press({Event::Tab});
    EXPECT_EQ(_cli->input(), "show stat");
    press({Event::Tab});
    EXPECT_EQ(_cli->input(), "show stats");
    press({Event::Tab});
    EXPECT_EQ(_cli->input(), "show status");
    press({Event::TabReverse});
    EXPECT_EQ(_cli->input(), "show stats");
    press({Event::Escape});
    EXPECT_EQ(_cli->input(), "show ");
}

TEST_F(TestCli, test_tui_cli_complete_keeps_the_text_after_the_cursor)
{
    Lines asked;
    make_cli({.complete = [&asked](std::string_view left) {
        asked.emplace_back(left);
        return Completion {.start = left.rfind('.') + 1, .candidates = {"filter", "filler"}};
    }});

    type("print(core.f)");
    press({Event::ArrowLeft, Event::Tab});
    EXPECT_EQ(asked, (Lines {"print(core.f"}));
    EXPECT_EQ(_cli->input(), "print(core.fil)");

    press({Event::Tab});
    EXPECT_EQ(_cli->input(), "print(core.filler)");
    press({Event::Tab});
    EXPECT_EQ(_cli->input(), "print(core.filter)");
    type("s");
    EXPECT_EQ(_cli->input(), "print(core.filters)");
    EXPECT_EQ(asked.size(), 1u);
}

TEST_F(TestCli, test_tui_cli_cancel_puts_the_cursor_back)
{
    make_cli({.complete = [](std::string_view) { return Completion {.start = 0, .candidates = {"abcd", "abef"}}; }});

    type("a)");
    press({Event::ArrowLeft, Event::Tab, Event::Tab});
    EXPECT_EQ(_cli->input(), "abcd)");

    press({Event::Escape});
    EXPECT_EQ(_cli->input(), "a)");
    type("x");
    EXPECT_EQ(_cli->input(), "ax)");
}

TEST_F(TestCli, test_tui_cli_moving_the_cursor_closes_the_menu)
{
    size_t asked = 0;
    make_cli({.complete = [&asked](std::string_view) {
        ++asked;
        return Completion {.start = 0, .candidates = {"abcd", "abef"}};
    }});

    type("a");
    press({Event::Tab, Event::ArrowLeft, Event::Tab});
    EXPECT_EQ(asked, 2u);
    EXPECT_EQ(_cli->input(), "abb");
}

TEST_F(TestCli, test_tui_cli_without_candidate)
{
    make_cli({.complete = [](std::string_view) { return Completion {}; }});

    type("abc");
    press({Event::Tab});

    EXPECT_EQ(_cli->input(), "abc");
}

TEST_F(TestCli, test_tui_cli_draws_output_by_default)
{
    make_cli({.completions = {{"get", {}}, {"grep", {}}}});
    _cli->add_output("hello");

    type("g");
    EXPECT_EQ(render(20, 4), (Lines {"hello", "", "────────────────────", "> g"}));
    press({Event::Tab});
    EXPECT_EQ(render(20, 4), (Lines {"hello", "────────────────────", "get  grep", "> g"}));
}

TEST_F(TestCli, test_tui_cli_without_output)
{
    make_cli({.prompt = "$> ", .completions = {{"get", {}}, {"grep", {}}}, .show_output = false});
    _cli->add_output("hidden");

    type("g");
    EXPECT_EQ(render(20, 3), (Lines {"$> g", "", ""}));
    press({Event::Tab});
    EXPECT_EQ(render(20, 3), (Lines {"$> g", "get  grep", ""}));
    press({Event::Return});
    EXPECT_EQ(_submitted, (Lines {"g"}));
}

TEST_F(TestCli, test_tui_cli_cursor)
{
    make_cli({.prompt = "$> ", .placeholder = "", .show_output = false});
    EXPECT_EQ(cursor_column(), 3);

    // after the last character, on the character the next one is inserted before
    type("sihd");
    EXPECT_EQ(cursor_column(), 7);
    press({Event::ArrowLeft});
    EXPECT_EQ(cursor_column(), 6);
    press({Event::Home});
    EXPECT_EQ(cursor_column(), 3);

    _cli->clear_input();
    press({Event::Character("\u00e9")});
    EXPECT_EQ(cursor_column(), 4);
    press({Event::ArrowLeft});
    EXPECT_EQ(cursor_column(), 3);
    EXPECT_EQ(render(20, 1), (Lines {"$> \u00e9"}));

    // same place with the output pane
    make_cli({.prompt = "> "});
    EXPECT_EQ(cursor_column(), 2);
    type("sihd");
    EXPECT_EQ(cursor_column(), 6);
}

TEST_F(TestCli, test_tui_cli_menu_height)
{
    std::vector<std::string> candidates;
    for (char c = 'a'; c <= 'z'; ++c)
        candidates.push_back(std::string("name_") + c);
    make_cli({.prompt = "$> ",
              .complete = [&candidates](std::string_view) { return Completion {.candidates = candidates}; },
              .show_output = false});
    const auto height = [this] {
        Element element = _component->Render();
        element->ComputeRequirement();
        return element->requirement().min_y;
    };

    // 8 cells by candidate, 3 by row
    render(25, 12);
    EXPECT_EQ(height(), 1);
    press({Event::Tab});
    EXPECT_EQ(height(), 1 + 9);
    EXPECT_EQ(render(25, 12)[1], "name_a  name_b  name_c");
    EXPECT_EQ(render(25, 12)[9], "name_y  name_z");

    // one by row: limited, and scrolled to the selected one
    render(9, 12);
    EXPECT_EQ(height(), 1 + 10);
    press({Event::TabReverse});
    EXPECT_EQ(_cli->input(), "name_z");
    EXPECT_EQ(render(9, 11)[10].substr(0, 6), "name_z");
}

TEST_F(TestCli, test_tui_cli_clear_input)
{
    make_cli({.completions = {{"get", {}}, {"grep", {}}}, .show_output = false});

    type("g");
    press({Event::Tab});
    _cli->clear_input();

    EXPECT_EQ(_cli->input(), "");
    EXPECT_EQ(render(20, 2), (Lines {">", ""}));
}

TEST_F(TestCli, test_tui_cli)
{
    if (sihd::sys::console::is_interactive() == false)
        GTEST_SKIP_("requires interaction");

    CompletionMap completions = {
        {"help", {}},
        {"quit", {}},
        {"get", {"name", "version", "status", "config"}},
        {"set", {"name", "verbose", "timeout"}},
        {"show", {"logs", "devices", "channels", "stats"}},
        {"start", {"service", "device"}},
        {"stop", {"service", "device"}},
    };

    ftxui::Component cli;

    auto cli_callback = [](Cli *cli, std::string_view input) {
        if (input.empty())
            return;
        if (input == "help")
        {
            cli->add_output("Available commands: help, quit, get, set, show, start, stop", OutputStyle::info);
            cli->add_output("Tab completes, Up searches history, Ctrl+L clears", OutputStyle::info);
        }
        else if (input == "quit")
        {
            cli->add_output("Bye!", OutputStyle::success);
        }
        else if (input.starts_with("get") || input.starts_with("set") || input.starts_with("show")
                 || input.starts_with("start") || input.starts_with("stop"))
        {
            cli->add_output(std::string("executed: ") + std::string(input), OutputStyle::success);
        }
        else
        {
            cli->add_output(std::string("unknown command: ") + std::string(input), OutputStyle::error);
        }
    };

    cli = CliComponent(std::move(cli_callback),
                       CliOptions {
                           .max_lines = 200,
                           .scroll_to_last_output = true,
                           .completions = std::move(completions),
                       });

    Cli & cli_component = dynamic_cast<Cli &>(*cli);
    cli_component.add_output("Type 'help' for available commands. Tab for completion. 'q' to quit.");

    auto renderer = ftxui::Renderer(cli, [&] {
        return window(text("cli") | hcenter | bold, cli->Render()) | size(WIDTH, EQUAL, 80) | size(HEIGHT, EQUAL, 20);
    });

    renderer |= ftxui::CatchEvent([&](ftxui::Event event) {
        if (event == Event::Character('q') && !cli->Focused())
            return true;
        return false;
    });

    auto screen = ftxui::ScreenInteractive::FitComponent();
    screen.Loop(renderer);
}

} // namespace test
