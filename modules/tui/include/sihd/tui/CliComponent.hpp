#ifndef __SIHD_TUI_CLICOMPONENT_HPP__
#define __SIHD_TUI_CLICOMPONENT_HPP__

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <ftxui/component/component.hpp>

namespace sihd::tui
{

using CompletionMap = std::map<std::string, std::vector<std::string>>;

// the candidates replace the text between start and the cursor
struct Completion
{
        size_t start = 0;
        std::vector<std::string> candidates = {};
};

struct CliOptions
{
        size_t max_lines = 1024;
        bool scroll_to_last_output = true;
        std::string prompt = "> ";
        std::string placeholder = "Type something... ";
        CompletionMap completions = {};
        // called on Tab with the text on the left of the cursor, replaces completions
        std::function<Completion(std::string_view)> complete = nullptr;
        // false: only the prompt and the completion menu are drawn, the application prints its own output
        bool show_output = true;
};

enum class OutputStyle
{
    normal,
    info,
    success,
    warning,
    error,
};

class Cli
{
    public:
        virtual ~Cli() = default;
        virtual void add_output(const std::string & line, OutputStyle style) = 0;
        void add_output(const std::string & line);
        virtual void clear_output() = 0;
        // not thread-safe: to call from the screen thread
        virtual const std::string & input() const = 0;
        virtual void clear_input() = 0;
};

ftxui::Component CliComponent(std::function<void(Cli *, std::string_view)> && on_input, CliOptions && options);

} // namespace sihd::tui

#endif
