#include "Completer.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include <sihd/core/Channel.hpp>
#include <sihd/lua.hpp>
#include <sihd/util/Named.hpp>
#include <sihd/util/Node.hpp>

namespace sihd::luabin
{

using namespace sihd::util;

namespace
{

constexpr std::array keywords = std::to_array<std::string_view>(
    {"and", "break", "do",  "else", "elseif", "end",    "false",  "for",  "function", "goto",  "if",
     "in",  "local", "nil", "not",  "or",     "repeat", "return", "then", "true",     "until", "while"});

enum class TokenType
{
    name,
    literal,
    symbol,
    comment,
    // no closing quote: the text starts after the quote
    open_string,
    // a comment or a long string running past the end of the line
    unfinished,
};

struct Token
{
        TokenType type;
        size_t start;
        std::string_view text;

        size_t end() const { return start + text.size(); }
};

struct NodeNames
{
        size_t start = 0;
        std::set<std::string> names = {};
};

using Tokens = std::span<const Token>;
using Names = std::set<std::string>;

// not isalpha: a name must not depend on the locale
bool is_digit(char character)
{
    return character >= '0' && character <= '9';
}

bool is_name_start(char character)
{
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || character == '_';
}

bool is_name_char(char character)
{
    return is_name_start(character) || is_digit(character);
}

bool is_number_char(char character)
{
    return is_name_char(character) || character == '.';
}

bool is_name(std::string_view text)
{
    return !text.empty() && is_name_start(text.front()) && std::ranges::all_of(text, is_name_char)
           && std::ranges::find(keywords, text) == keywords.end();
}

Token make_token(TokenType type, std::string_view line, size_t start, size_t end)
{
    return {.type = type, .start = start, .text = line.substr(start, end - start)};
}

Token read_quoted(std::string_view line, size_t start)
{
    for (size_t i = start + 1; i < line.size(); ++i)
    {
        if (line[i] == '\\')
            ++i;
        else if (line[i] == line[start])
            return make_token(TokenType::literal, line, start, i + 1);
    }
    return make_token(TokenType::open_string, line, start + 1, line.size());
}

// [[...]] or [==[...]==], nothing when none opens at bracket
std::optional<size_t> long_bracket_end(std::string_view line, size_t bracket)
{
    if (bracket >= line.size() || line[bracket] != '[')
        return std::nullopt;
    const size_t second = line.find_first_not_of('=', bracket + 1);
    if (second == std::string_view::npos || line[second] != '[')
        return std::nullopt;
    const std::string closing = "]" + std::string(second - bracket - 1, '=') + "]";
    const size_t end = line.find(closing, second + 1);
    return end == std::string_view::npos ? end : end + closing.size();
}

Token read_token(std::string_view line, size_t start)
{
    const std::string_view rest = line.substr(start);
    const bool is_comment = rest.starts_with("--");

    if (rest.front() == '"' || rest.front() == '\'')
        return read_quoted(line, start);

    if (const auto end = long_bracket_end(line, is_comment ? start + 2 : start); end.has_value())
    {
        if (*end == std::string_view::npos)
            return make_token(TokenType::unfinished, line, start, line.size());
        return make_token(is_comment ? TokenType::comment : TokenType::literal, line, start, *end);
    }
    if (is_comment)
        return make_token(TokenType::unfinished, line, start, line.size());

    if (is_name_start(rest.front()) || is_digit(rest.front()))
    {
        const bool is_number = is_digit(rest.front());
        const auto last = std::ranges::find_if_not(rest, is_number ? is_number_char : is_name_char);
        const size_t end = start + static_cast<size_t>(last - rest.begin());
        return make_token(is_number ? TokenType::literal : TokenType::name, line, start, end);
    }

    for (const std::string_view symbol : {"...", "..", "::"})
    {
        if (rest.starts_with(symbol))
            return make_token(TokenType::symbol, line, start, start + symbol.size());
    }
    return make_token(TokenType::symbol, line, start, start + 1);
}

std::vector<Token> tokenize(std::string_view line)
{
    constexpr std::string_view spaces = " \t\r\n";
    std::vector<Token> tokens;

    size_t start = line.find_first_not_of(spaces);
    while (start != std::string_view::npos)
    {
        const Token token = read_token(line, start);
        if (token.type != TokenType::comment)
            tokens.push_back(token);
        start = line.find_first_not_of(spaces, token.end());
    }
    return tokens;
}

bool is_symbol(Tokens tokens, std::string_view text)
{
    return !tokens.empty() && tokens.back().type == TokenType::symbol && tokens.back().text == text;
}

// a.b.c at the end of the tokens, empty when anything else has to be evaluated
std::vector<std::string_view> dotted_names(Tokens tokens)
{
    std::vector<std::string_view> names;
    while (!tokens.empty() && tokens.back().type == TokenType::name)
    {
        names.push_back(tokens.back().text);
        tokens = tokens.first(tokens.size() - 1);
        if (is_symbol(tokens, ":"))
            return {};
        if (!is_symbol(tokens, "."))
        {
            std::ranges::reverse(names);
            return names;
        }
        tokens = tokens.first(tokens.size() - 1);
    }
    return {};
}

void push_string(lua_State *state, std::string_view text)
{
    lua_pushlstring(state, text.data(), text.size());
}

// nil when only a Lua function could tell the member of the value on the top
void replace_by_member(lua_State *state, std::string_view name)
{
    // a chain of __index tables may loop
    constexpr int max_depth = 32;

    for (int depth = 0; depth < max_depth; ++depth)
    {
        if (lua_istable(state, -1))
        {
            push_string(state, name);
            if (lua_rawget(state, -2) != LUA_TNIL)
            {
                lua_remove(state, -2);
                return;
            }
            lua_pop(state, 1);
        }

        const int index_type = luaL_getmetafield(state, -1, "__index");
        if (index_type == LUA_TNIL)
            break;
        if (lua_iscfunction(state, -1))
        {
            lua_insert(state, -2);
            push_string(state, name);
            if (lua_pcall(state, 2, 1, 0) != LUA_OK)
            {
                lua_pop(state, 1);
                lua_pushnil(state);
            }
            return;
        }
        lua_remove(state, -2);
        if (index_type != LUA_TTABLE)
            break;
    }
    lua_pop(state, 1);
    lua_pushnil(state);
}

void push_value(lua_State *state, const std::vector<std::string_view> & names)
{
    lua_pushglobaltable(state);
    for (const std::string_view name : names)
        replace_by_member(state, name);
}

void add_name(Names & names, std::string_view name)
{
    if (is_name(name) && !name.starts_with("__"))
        names.emplace(name);
}

void add_keys(lua_State *state, Names & names, bool only_functions)
{
    lua_pushnil(state);
    while (lua_next(state, -2) != 0)
    {
        if (lua_type(state, -2) == LUA_TSTRING && (!only_functions || lua_isfunction(state, -1)))
            add_name(names, lua_tostring(state, -2));
        lua_pop(state, 1);
    }
}

void add_bound_members(lua_State *state, Names & names, bool only_functions)
{
    add_keys(state, names, only_functions);
    if (lua_rawgetp(state, -1, luabridge::detail::getPropgetKey()) == LUA_TTABLE && !only_functions)
        add_keys(state, names, false);
    lua_pop(state, 1);
}

// false when the metatable on the top is not a luabridge one
bool add_bound_class(lua_State *state, Names & names, bool only_functions)
{
    const bool bound = lua_rawgetp(state, -1, luabridge::detail::getPropgetKey()) == LUA_TTABLE;
    lua_pop(state, 1);
    if (!bound)
        return false;

    add_bound_members(state, names, only_functions);
    if (lua_rawgetp(state, -1, luabridge::detail::getParentKey()) == LUA_TTABLE)
    {
        const auto parents = static_cast<lua_Integer>(lua_rawlen(state, -1));
        for (lua_Integer i = 1; i <= parents; ++i)
        {
            if (lua_rawgeti(state, -1, i) == LUA_TTABLE)
                add_bound_members(state, names, only_functions);
            lua_pop(state, 1);
        }
    }
    lua_pop(state, 1);
    return true;
}

// nullptr when the value on the top is not a T
template <typename T>
T *bound_object(lua_State *state)
{
    if (lua_type(state, -1) != LUA_TUSERDATA || !luabridge::Stack<T *>::isInstance(state, -1))
        return nullptr;
    const auto object = luabridge::Stack<T *>::get(state, -1);
    return object ? *object : nullptr;
}

// the value on the top is consumed
Names value_members(lua_State *state, bool only_functions)
{
    constexpr int max_depth = 32;
    Names names;

    if (Node *node = bound_object<Node>(state); node != nullptr && !only_functions)
    {
        for (const std::string & child : node->children_keys())
            add_name(names, child);
    }

    for (int depth = 0; depth < max_depth; ++depth)
    {
        if (lua_istable(state, -1))
            add_keys(state, names, only_functions);
        if (lua_getmetatable(state, -1) == 0)
            break;
        if (add_bound_class(state, names, only_functions))
        {
            lua_pop(state, 1);
            break;
        }
        lua_pushliteral(state, "__index");
        lua_rawget(state, -2);
        lua_replace(state, -3);
        lua_pop(state, 1);
        if (!lua_istable(state, -1))
            break;
    }
    lua_pop(state, 1);
    return names;
}

NodeNames node_names(Named *from, std::string_view method, std::string_view typed)
{
    const bool is_path = method == "find" || method == "find_channel";
    const bool only_channels = method == "find_channel" || method == "get_channel";
    const bool only_children = method == "get_child" || method == "remove_child_name";
    if (from == nullptr || (!is_path && !only_channels && !only_children))
        return {};

    NodeNames found;
    Named *container = from;
    if (is_path)
    {
        const size_t separator = typed.rfind(Named::separator);
        if (separator != std::string_view::npos)
        {
            // leading separators walk up the tree, the last one included
            const bool only_separators = typed.find_first_not_of(Named::separator) >= separator;
            container = from->find(std::string(typed.substr(0, separator + (only_separators ? 1 : 0))));
            found.start = separator + 1;
        }
        else if (typed.starts_with('/'))
        {
            container = from->root();
            found.start = 1;
        }
    }

    const auto *node = dynamic_cast<Node *>(container);
    if (node == nullptr)
        return {};
    for (const std::string & name : node->children_keys())
    {
        const Named *child = node->get_child(name);
        const bool leads_to_channels = is_path && dynamic_cast<const Node *>(child) != nullptr;
        if (!only_channels || dynamic_cast<const core::Channel *>(child) != nullptr || leads_to_channels)
            found.names.insert(name);
    }
    return found;
}

tui::Completion matching(size_t start, std::string_view partial, const Names & names)
{
    tui::Completion completion {.start = start};
    std::ranges::copy_if(names, std::back_inserter(completion.candidates), [partial](const std::string & name) {
        return name.starts_with(partial);
    });
    return completion;
}

// object:method("typed, without its closing quote
tui::Completion complete_node_name(lua_State *state, Tokens before, const Token & typed)
{
    if (is_symbol(before, "("))
        before = before.first(before.size() - 1);
    if (before.size() < 2 || before.back().type != TokenType::name)
        return {};
    const std::string_view method = before.back().text;
    before = before.first(before.size() - 1);
    if (!is_symbol(before, ":"))
        return {};
    const auto names = dotted_names(before.first(before.size() - 1));
    if (names.empty())
        return {};

    push_value(state, names);
    const NodeNames found = node_names(bound_object<Named>(state), method, typed.text);
    lua_pop(state, 1);
    return matching(typed.start + found.start, typed.text.substr(found.start), found.names);
}

} // namespace

Completer::Completer(lua::Vm & vm): _vm(vm) {}

tui::Completion Completer::complete(std::string_view line) const
{
    lua_State *state = _vm.lua_state();
    lua::LuaGilGuard guard(state);

    const std::vector<Token> all_tokens = tokenize(line);
    Tokens tokens = all_tokens;

    std::string_view partial;
    if (!tokens.empty())
    {
        const Token & last = tokens.back();
        const Tokens before = tokens.first(tokens.size() - 1);
        if (last.type == TokenType::unfinished)
            return {};
        if (last.type == TokenType::open_string)
            return complete_node_name(state, before, last);
        if (last.end() == line.size())
        {
            if (last.type == TokenType::literal)
                return {};
            if (last.type == TokenType::name)
            {
                partial = last.text;
                tokens = before;
            }
        }
    }
    const size_t start = line.size() - partial.size();

    const bool only_methods = is_symbol(tokens, ":");
    if (only_methods || is_symbol(tokens, "."))
    {
        const auto names = dotted_names(tokens.first(tokens.size() - 1));
        if (names.empty())
            return {};
        push_value(state, names);
        return matching(start, partial, value_members(state, only_methods));
    }

    lua_pushglobaltable(state);
    Names names = value_members(state, false);
    names.insert(keywords.begin(), keywords.end());
    return matching(start, partial, names);
}

} // namespace sihd::luabin
