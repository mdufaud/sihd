#include <array>
#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <wait_for.hpp>

#include <gtest/gtest.h>

#include <sihd/sys/Poll.hpp>
#include <sihd/sys/Pty.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/sys/proc.hpp>
#include <sihd/sys/program.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>

namespace test
{
SIHD_LOGGER;
using namespace sihd::util;
using namespace sihd::sys;

constexpr std::string_view key_tab = "\t";
constexpr std::string_view key_enter = "\r";
constexpr std::string_view key_up = "\x1b[A";
constexpr std::string_view key_left = "\x1b[D";
constexpr std::string_view key_ctrl_c = "\x03";
constexpr std::string_view key_ctrl_d = "\x04";

// program::path() -> <build>/test/bin/sihd_luabin, the interpreter -> <build>/bin/sihd_lua
std::string interpreter_path()
{
    const std::string build_dir = fs::parent(fs::parent(fs::parent(program::path())));
    return fs::combine(build_dir, build::is_windows ? "bin/sihd_lua.exe" : "bin/sihd_lua");
}

class TestRepl: public ::testing::Test
{
    protected:
        TestRepl() { LoggerManager::stream(); }

        ~TestRepl() override { LoggerManager::clear_loggers(); }

        void SetUp() override
        {
            if constexpr (build::is_emscripten)
                GTEST_SKIP() << "emscripten has neither pty nor process";
        }

        void start_prompt()
        {
            _pty = Pty::create();
            ASSERT_NE(_pty.get(), nullptr);
            _pty->set_shell(interpreter_path());
            _pty->set_size({.cols = columns, .rows = 24, .xpixel = 0, .ypixel = 0});
            ASSERT_TRUE(_pty->spawn());
            ASSERT_TRUE(shows("$> "));
        }

        // reads the terminal up to the text: a script result is written so that the typed line does not hold it
        bool shows(std::string_view text)
        {
            Poll poll(1);
            poll.set_read_fd(_pty->read_fd());
            _seen.clear();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (_seen.find(text) == std::string::npos)
            {
                const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now());
                if (remaining.count() <= 0 || poll.poll(static_cast<int>(remaining.count())) <= 0)
                    return false;
                std::array<char, 1024> buffer {};
                const ssize_t bytes = _pty->read(buffer.data(), buffer.size());
                if (bytes <= 0)
                    return false;
                _seen.append(buffer.data(), static_cast<size_t>(bytes));
            }
            return true;
        }

        void type(std::initializer_list<std::string_view> keys)
        {
            for (const std::string_view key : keys)
                ASSERT_EQ(_pty->write(key.data(), key.size()), static_cast<ssize_t>(key.size()));
        }

        bool ends()
        {
            return wait_for([this] { return !_pty->is_running(); }, std::chrono::seconds(5));
        }

        static constexpr uint16_t columns = 80;

        std::unique_ptr<Pty> _pty;
        std::string _seen;
};

TEST_F(TestRepl, test_repl_redirected_input)
{
    const std::string interpreter = interpreter_path();
    std::string output;
    auto exit_code = proc::execute({interpreter},
                                   {
                                       .timeout = std::chrono::seconds(10),
                                       .to_stdin = "print(6 * 7)\nx = 'kept'\nprint(x)\n",
                                       .stdout_callback = [&output](std::string_view text) { output += text; },
                                   });

    EXPECT_EQ(exit_code.get(), 0);
    std::erase(output, '\r');
    EXPECT_EQ(output, "$> 42\n$> $> kept\n$> \n");
}

TEST_F(TestRepl, test_repl_runs_lines_until_ctrl_d)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "no pty to poll";
    ASSERT_NO_FATAL_FAILURE(start_prompt());

    ASSERT_NO_FATAL_FAILURE(type({"x = 6", key_enter, "print('<' .. x * 7 .. '>')", key_enter}));
    EXPECT_TRUE(shows("<42>")) << _seen;
    ASSERT_NO_FATAL_FAILURE(type({"error('<' .. x .. '>')", key_enter}));
    EXPECT_TRUE(shows("<6> (code = 1)")) << _seen;

    ASSERT_NO_FATAL_FAILURE(type({"text", key_ctrl_d, key_ctrl_c, key_ctrl_d}));
    ASSERT_TRUE(ends());
    EXPECT_EQ(_pty->wait(), 0);
}

TEST_F(TestRepl, test_repl_tab_completes)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "no pty to poll";
    ASSERT_NO_FATAL_FAILURE(start_prompt());

    ASSERT_NO_FATAL_FAILURE(type({"c = sihd.core.Core('core', nil)", key_enter}));
    ASSERT_NO_FATAL_FAILURE(type({"f = sihd.core.DevFi", key_tab, "('filter', c)", key_enter}));
    ASSERT_NO_FATAL_FAILURE(type({"print('<' .. c.fil", key_tab, ":full_", key_tab, "() .. '>')", key_enter}));
    EXPECT_TRUE(shows("<core.filter>")) << _seen;

    // the menu shows both, a second Tab picks the first
    ASSERT_NO_FATAL_FAILURE(type({"c:find", key_tab}));
    EXPECT_TRUE(shows("find_channel")) << _seen;
    ASSERT_NO_FATAL_FAILURE(type({key_tab, "('fi", key_tab, "'):set_conf({}) print('<' .. 'done' .. '>')", key_enter}));
    EXPECT_TRUE(shows("<done>")) << _seen;
}

TEST_F(TestRepl, test_repl_edits_the_line)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "no pty to poll";
    ASSERT_NO_FATAL_FAILURE(start_prompt());

    ASSERT_NO_FATAL_FAILURE(type({"print('<' .. 1 * 7)", key_left, " .. '>'", key_enter}));

    EXPECT_TRUE(shows("<7>")) << _seen;
}

TEST_F(TestRepl, test_repl_history)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "no pty to poll";
    ASSERT_NO_FATAL_FAILURE(start_prompt());

    ASSERT_NO_FATAL_FAILURE(type({"n = (n or 0) + 1 print('<' .. n .. '>')", key_enter}));
    EXPECT_TRUE(shows("<1>")) << _seen;
    ASSERT_NO_FATAL_FAILURE(type({key_up, key_enter}));
    EXPECT_TRUE(shows("<2>")) << _seen;
}

TEST_F(TestRepl, test_repl_ctrl_c_drops_the_line)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "no pty to poll";
    ASSERT_NO_FATAL_FAILURE(start_prompt());

    ASSERT_NO_FATAL_FAILURE(type({"dropped = true", key_ctrl_c, "print('<' .. tostring(dropped) .. '>')", key_enter}));

    EXPECT_TRUE(shows("<nil>")) << _seen;
}

TEST_F(TestRepl, test_repl_pasted_lines)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "no pty to poll";
    ASSERT_NO_FATAL_FAILURE(start_prompt());

    ASSERT_NO_FATAL_FAILURE(type({"a = 1\rb = a + 1\rprint('<' .. a + b .. '>')\r"}));

    EXPECT_TRUE(shows("<3>")) << _seen;
}

TEST_F(TestRepl, test_repl_script_reads_the_terminal)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "no pty to poll";
    ASSERT_NO_FATAL_FAILURE(start_prompt());

    ASSERT_NO_FATAL_FAILURE(type({"print('<' .. 'ask' .. '>') line = io.read()", key_enter}));
    ASSERT_TRUE(shows("<ask>")) << _seen;
    ASSERT_NO_FATAL_FAILURE(type({"answer\n"}));
    ASSERT_TRUE(shows("$> ")) << _seen;
    ASSERT_NO_FATAL_FAILURE(type({"print('<' .. line .. '>')", key_enter}));
    EXPECT_TRUE(shows("<answer>")) << _seen;
}

TEST_F(TestRepl, test_repl_keeps_an_unfinished_output_line)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "no pty to poll";
    ASSERT_NO_FATAL_FAILURE(start_prompt());

    ASSERT_NO_FATAL_FAILURE(type({"io.write('<' .. 'end' .. '>')", key_enter}));

    // the row of spaces moves the prompt to the next line
    EXPECT_TRUE(shows("<end>" + std::string(columns, ' ') + "\r")) << _seen;
}

} // namespace test
