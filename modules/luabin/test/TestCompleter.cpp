#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include <sihd/core/Core.hpp>
#include <sihd/core/DevFilter.hpp>
#include <sihd/lua.hpp>
#include <sihd/util/Logger.hpp>

#include "Completer.hpp"

namespace test
{
SIHD_LOGGER;
using namespace sihd::util;
using sihd::luabin::Completer;

using Names = std::vector<std::string>;

class TestCompleter: public ::testing::Test
{
    protected:
        TestCompleter() { LoggerManager::stream(); }

        ~TestCompleter() override { LoggerManager::clear_loggers(); }

        void SetUp() override
        {
            sihd::lua::LuaUtilApi::load_all(_vm);
            sihd::lua::LuaCoreApi::load(_vm);
            run("core = sihd.core.Core('core', nil) "
                "core:add_channel('chan', 'int', 1) "
                "filter = sihd.core.DevFilter('filter', core) "
                "filter:add_channel('in', 'int', 1) "
                "group = sihd.util.Node('group', core) "
                "plain = sihd.util.Named('plain', group)");
        }

        void run(const std::string & code)
        {
            auto res = _vm.do_string(code);
            ASSERT_TRUE(res) << res.error().message;
        }

        Names complete(std::string_view line)
        {
            const int stack = lua_gettop(_vm.lua_state());
            const auto completion = Completer(_vm).complete(line);
            EXPECT_EQ(lua_gettop(_vm.lua_state()), stack) << line;
            return completion.candidates;
        }

        // what the line becomes with its only candidate
        std::string completed(std::string_view line)
        {
            const auto completion = Completer(_vm).complete(line);
            if (completion.candidates.size() != 1)
                return "";
            return std::string(line.substr(0, completion.start)) + completion.candidates[0];
        }

        static bool contains(const Names & names, std::string_view name)
        {
            return std::ranges::find(names, name) != names.end();
        }

        sihd::lua::Vm _vm;
};

TEST_F(TestCompleter, test_completer_globals_and_keywords)
{
    EXPECT_EQ(complete("co"), (Names {"collectgarbage", "core", "coroutine"}));
    EXPECT_EQ(complete("whi"), (Names {"while"}));
    EXPECT_EQ(complete("x = f"), (Names {"false", "filter", "for", "function"}));
    EXPECT_EQ(completed("print(gro"), "print(group");
    EXPECT_EQ(completed("a..gro"), "a..group");
    EXPECT_EQ(complete("nothing_like_this"), Names {});

    const Names all = complete("");
    EXPECT_TRUE(contains(all, "sihd"));
    EXPECT_TRUE(contains(all, "end"));
}

TEST_F(TestCompleter, test_completer_namespaces)
{
    EXPECT_EQ(completed("si"), "sihd");
    EXPECT_EQ(completed("x = sihd.cor"), "x = sihd.core");
    EXPECT_EQ(completed("sihd.version_ma"), "sihd.version_major");
    EXPECT_EQ(complete("sihd.core.DevW"), (Names {"DevWorker", "DevWorkerPool"}));
    EXPECT_EQ(complete("string.re"), (Names {"rep", "reverse"}));
}

TEST_F(TestCompleter, test_completer_tables)
{
    run("conf = {first = 1, second = function() end, ['not a name'] = 1, ['end'] = 1, 10, 20}");

    EXPECT_EQ(complete("conf."), (Names {"first", "second"}));
    EXPECT_EQ(complete("conf:"), (Names {"second"}));
    EXPECT_EQ(complete("conf.first."), Names {});

    run("text = 'abc'");
    EXPECT_EQ(complete("text:re"), (Names {"rep", "reverse"}));
}

TEST_F(TestCompleter, test_completer_table_classes)
{
    run("Base = {hello = function() end} Base.__index = Base "
        "Child = setmetatable({bye = function() end}, Base) Child.__index = Child "
        "object = setmetatable({own = 1}, Child)");

    EXPECT_EQ(complete("object."), (Names {"bye", "hello", "own"}));
    EXPECT_EQ(complete("object:"), (Names {"bye", "hello"}));

    run("loop = {} loop.__index = loop setmetatable(loop, loop)");
    EXPECT_EQ(complete("loop."), Names {});
    EXPECT_EQ(complete("loop.a.b"), Names {});
}

TEST_F(TestCompleter, test_completer_never_runs_lua)
{
    run("calls = 0 "
        "function called() calls = calls + 1 return core end "
        "lazy = setmetatable({}, {__index = function() calls = calls + 1 return core end})");

    EXPECT_EQ(complete("called()."), Names {});
    EXPECT_EQ(complete("called():"), Names {});
    EXPECT_EQ(complete("called():find('"), Names {});
    EXPECT_EQ(complete("lazy.core."), Names {});
    EXPECT_EQ(complete("lazy."), Names {});
    run("assert(calls == 0)");
}

TEST_F(TestCompleter, test_completer_named_methods)
{
    const Names named_methods = {"class_name", "description", "find", "full_name", "name", "parent", "root"};
    EXPECT_EQ(complete("plain:"), named_methods);

    Names named_members = named_methods;
    named_members.insert(named_members.begin(), "c_ptr");
    EXPECT_EQ(complete("plain."), named_members);
}

TEST_F(TestCompleter, test_completer_node_members)
{
    EXPECT_EQ(complete("core:se"), (Names {"service_ctrl", "set_conf", "setup"}));
    EXPECT_EQ(complete("core:fi"), (Names {"find", "find_channel"}));
    EXPECT_EQ(complete("core.fi"), (Names {"filter", "find", "find_channel"}));
    EXPECT_EQ(complete("core.gr"), (Names {"group"}));
    EXPECT_EQ(complete("core.group.pl"), (Names {"plain"}));
    EXPECT_EQ(completed("core.filter:set_"), "core.filter:set_conf");
    EXPECT_EQ(complete("core.chan:wri"), (Names {"write", "write_array"}));
    EXPECT_EQ(complete("core.missing."), Names {});
    // 'in' is a Lua keyword: filter.in does not parse
    EXPECT_FALSE(contains(complete("filter."), "in"));
}

TEST_F(TestCompleter, test_completer_node_paths)
{
    EXPECT_EQ(complete("core:find(\""), (Names {"chan", "filter", "group"}));
    EXPECT_EQ(completed("core:find(\"fi"), "core:find(\"filter");
    EXPECT_EQ(completed("core:find('group.pl"), "core:find('group.plain");
    EXPECT_EQ(completed("core.group:find('..fi"), "core.group:find('..filter");
    EXPECT_EQ(completed("core.group:find('.pl"), "core.group:find('.plain");
    EXPECT_EQ(completed("core.group:find('/fi"), "core.group:find('/filter");
    EXPECT_EQ(completed("core.group:find('/group.pl"), "core.group:find('/group.plain");
    EXPECT_EQ(complete("core:find('missing."), Names {});
    EXPECT_EQ(completed("core:find 'fi"), "core:find 'filter");
}

TEST_F(TestCompleter, test_completer_child_names)
{
    EXPECT_EQ(complete("core:get_child('"), (Names {"chan", "filter", "group"}));
    EXPECT_EQ(complete("core:get_child('group.pl"), Names {});
    EXPECT_EQ(completed("core:remove_child_name('gr"), "core:remove_child_name('group");
    EXPECT_EQ(complete("core:get_channel('"), (Names {"chan"}));
    // a device leads to its channels
    EXPECT_EQ(complete("core:find_channel('"), (Names {"chan", "filter", "group"}));
    EXPECT_EQ(completed("core:find_channel('filter.i"), "core:find_channel('filter.in");
    EXPECT_EQ(complete("core:find_channel('group.pl"), Names {});
}

TEST_F(TestCompleter, test_completer_other_strings)
{
    EXPECT_EQ(complete("x = 'co"), Names {});
    EXPECT_EQ(complete("print('co"), Names {});
    EXPECT_EQ(complete("core:set_conf('co"), Names {});
    EXPECT_EQ(complete("conf:find('co"), Names {});
    EXPECT_EQ(complete("text = 'it\\'s co"), Names {});
    EXPECT_EQ(complete("x = 'done' .. gro"), (Names {"group"}));
    EXPECT_EQ(complete("x = [[ co"), Names {});
    EXPECT_EQ(complete("x = [==[ ]] ]==] .. gro"), (Names {"group"}));
}

TEST_F(TestCompleter, test_completer_comments_and_numbers)
{
    EXPECT_EQ(complete("x = 1 -- co"), Names {});
    EXPECT_EQ(complete("--"), Names {});
    EXPECT_EQ(complete("--[[ co"), Names {});
    EXPECT_EQ(complete("--[[ note ]] gro"), (Names {"group"}));
    EXPECT_EQ(complete("x = 0xc"), Names {});
    EXPECT_EQ(complete("x = 1."), Names {});
}

TEST_F(TestCompleter, test_completer_values_without_members)
{
    EXPECT_EQ(complete("nothing."), Names {});
    EXPECT_EQ(complete("nothing.at.all."), Names {});
    EXPECT_EQ(complete("print."), Names {});
    EXPECT_EQ(complete("."), Names {});
    EXPECT_EQ(complete(":"), Names {});
    EXPECT_EQ(complete("core:find."), Names {});
    EXPECT_EQ(complete("io.stdout:se"), (Names {"seek", "setvbuf"}));
    EXPECT_EQ(complete("io.stdout:find('"), Names {});
}

} // namespace test
