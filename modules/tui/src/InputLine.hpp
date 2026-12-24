#ifndef __SIHD_TUI_INPUTLINE_HPP__
#define __SIHD_TUI_INPUTLINE_HPP__

#include <functional>
#include <string>

#include <ftxui/component/component.hpp>
#include <ftxui/component/component_base.hpp>
#include <ftxui/dom/elements.hpp>

namespace sihd::tui
{

// ftxui misplaces the cursor of an empty input: the line is drawn here
class InputLine: public ftxui::ComponentBase
{
    public:
        InputLine(std::string prompt, std::string placeholder);
        ~InputLine() = default;

        [[nodiscard]] const std::string & content() const;
        void set_content(std::string content);
        [[nodiscard]] size_t cursor() const;
        void set_cursor(size_t position);
        void clear();

        std::function<void()> on_enter;
        std::function<void()> on_change;

    private:
        ftxui::Element OnRender() override;
        ftxui::Component ActiveChild() override;

        std::string _prompt;
        std::string _placeholder;
        std::string _content;
        int _cursor_pos = 0;
        ftxui::Component _input;
};

} // namespace sihd::tui

#endif
