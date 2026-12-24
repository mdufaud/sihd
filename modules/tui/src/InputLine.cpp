#include "InputLine.hpp"

#include <ftxui/component/component_options.hpp>

namespace sihd::tui
{

using namespace ftxui;

namespace
{

// end of the utf-8 glyph starting at pos (ftxui's GlyphNext is an internal header)
size_t glyph_end(const std::string & str, size_t pos)
{
    ++pos;
    while (pos < str.size() && ((unsigned char)str[pos] & 0xC0) == 0x80)
        ++pos;
    return pos;
}

} // namespace

InputLine::InputLine(std::string prompt, std::string placeholder):
    _prompt(std::move(prompt)),
    _placeholder(std::move(placeholder))
{
    InputOption options;
    options.content = &_content;
    options.cursor_position = &_cursor_pos;
    options.multiline = false;
    options.on_enter = [this] {
        if (on_enter)
            on_enter();
    };
    // only typing triggers this: set_content does not
    options.on_change = [this] {
        if (on_change)
            on_change();
    };
    _input = Input(options);
    Add(_input);
}

void InputLine::set_content(std::string content)
{
    _content = std::move(content);
    _cursor_pos = (int)_content.size();
}

size_t InputLine::cursor() const
{
    return std::min((size_t)std::max(_cursor_pos, 0), _content.size());
}

void InputLine::set_cursor(size_t position)
{
    _cursor_pos = (int)std::min(position, _content.size());
}

const std::string & InputLine::content() const
{
    return _content;
}

ftxui::Component InputLine::ActiveChild()
{
    return _input;
}

void InputLine::clear()
{
    _content.clear();
    _cursor_pos = 0;
}

Element InputLine::OnRender()
{
    Elements parts;
    if (!_prompt.empty())
        parts.push_back(text(_prompt));

    if (!Focused())
    {
        parts.push_back(_content.empty() ? text(_placeholder) | dim : text(_content));
        parts.push_back(filler());
        return hbox(std::move(parts));
    }

    const size_t caret = this->cursor();
    const bool at_end = caret == _content.size();
    const size_t block_end = at_end ? caret : glyph_end(_content, caret);

    parts.push_back(text(_content.substr(0, caret)));
    parts.push_back(text(at_end ? " " : _content.substr(caret, block_end - caret)) | focusCursorBlockBlinking);
    parts.push_back(text(_content.substr(block_end)));
    parts.push_back(filler());
    return hbox(std::move(parts)) | xframe;
}

} // namespace sihd::tui
