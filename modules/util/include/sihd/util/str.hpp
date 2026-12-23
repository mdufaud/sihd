#ifndef __SIHD_UTIL_STR_HPP__
#define __SIHD_UTIL_STR_HPP__

#include <charconv>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <vector>

#include <sihd/util/IArray.hpp>
#include <sihd/util/IArrayView.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/Slice.hpp>
#include <sihd/util/Timestamp.hpp>
#include <sihd/util/ZStringView.hpp>
#include <sihd/util/build.hpp>

namespace sihd::util::str
{

#if defined(__SIHD_WINDOWS__)
std::string to_str(std::wstring_view view);
std::wstring to_wstr(std::string_view view);
std::u32string to_u32str(std::string_view view);
#endif

size_t table_len(char **table);
size_t table_len(const char **table);
std::span<const char *> table_span(char **table);
std::span<const char *> table_span(const char **table);

// pcre2 bounds backtracking with its match limits: the subject size only bounds the memory spent per call
inline constexpr size_t default_regex_max_size = 1024 * 1024;

Result<bool> regex_match(std::string_view str, std::string_view pattern, size_t max_size = default_regex_max_size);
Result<std::vector<std::string>>
    regex_search(std::string_view str, std::string_view pattern, size_t max_size = default_regex_max_size);
Result<std::string> regex_replace(const std::string & str,
                                  const std::string & pattern,
                                  const std::string & replace,
                                  size_t max_size = default_regex_max_size);
Result<std::vector<std::string>> regex_filter(std::span<const std::string> input,
                                              const std::string & pattern,
                                              size_t max_size = default_regex_max_size);
Result<std::vector<std::string>> regex_filter(std::span<std::string_view> input,
                                              const std::string & pattern,
                                              size_t max_size = default_regex_max_size);
Result<std::vector<std::string>>
    regex_filter(std::span<const char *> input, const std::string & pattern, size_t max_size = default_regex_max_size);

// fnmatch syntax: '*', '?', '[set]' with '!' negation, a-z ranges, [:alpha:] classes and '\' escapes
bool glob_match(std::string_view str, std::string_view pattern, bool ignore_case = false);
std::vector<std::string>
    glob_filter(std::span<const std::string> input, std::string_view pattern, bool ignore_case = false);
std::vector<std::string>
    glob_filter(std::span<std::string_view> input, std::string_view pattern, bool ignore_case = false);
std::vector<std::string> glob_filter(std::span<const char *> input, std::string_view pattern, bool ignore_case = false);

void append_sep(std::string & str, std::string_view append, std::string_view sep = ",");

std::string timeoffset_str(Timestamp t, bool total_parenthesis = false, bool nano_resolution = false);
std::string localtimeoffset_str(Timestamp t, bool total_parenthesis = false, bool nano_resolution = false);
// fmt strftime -> "%Y-%m-%d %H:%M:%S" - a std::string because strftime reads a C string
std::string format_time(Timestamp t, ZStringView format);
std::string format_localtime(Timestamp t, ZStringView format);
// With explicit locale (default: C locale) - note: strftime uses C locale unless setlocale called
std::string format_time(Timestamp t, ZStringView format, const std::locale & loc);
std::string format_localtime(Timestamp t, ZStringView format, const std::locale & loc);

std::string word_wrap(std::string_view s, size_t max_width, bool append_hyphen = true);
std::string wrap(std::string_view s, size_t max_width, std::string_view end_with = "...");

// si -> 1K = 1000B
// iec -> 1K = 1024B
std::string bytes_str(int64_t bytes, bool iec = true);

// control characters and punctuation included
std::string generate_random(size_t size);
// alphanumeric only: safe for file names
std::string generate_random_printable(size_t size);

bool print(std::string_view str);
bool println(std::string_view str);

// you own the pointer
char *csub(std::string_view str, Slice slice = {});

std::string demangle(const std::string & name);
template <typename T>
std::string demangle_type_name(const T & type)
{
    return str::demangle(typeid(type).name());
}

std::string format(const char *format, ...);

bool is_all_spaces(std::string_view s);
bool is_digit(int c, uint16_t base = 10);
bool is_number(std::string_view s, uint16_t base = 10);
bool starts_with(std::string_view s, std::string_view start, std::string_view suffix = "");
bool ends_with(std::string_view s, std::string_view end, std::string_view prefix = "");

std::vector<std::string> split(std::string_view str);
std::vector<std::string> split(std::string_view str, char delimiter);
std::vector<std::string> split(std::string_view str, std::string_view delimiter);
std::pair<std::string_view, std::string_view> split_pair_view(std::string_view str, std::string_view delimiter);
std::pair<std::string, std::string> split_pair(std::string_view str, std::string_view delimiter);

std::string join(std::initializer_list<std::string_view> list, std::string_view join_str = "\n");
std::string join(std::span<std::string_view> list, std::string_view join_str = "\n");
std::string join(std::span<const std::string> list, std::string_view join_str = "\n");
std::string join(std::span<const char *> list, std::string_view join_str = "\n");

std::string_view ltrim(std::string_view s);
std::string_view rtrim(std::string_view s);
std::string_view trim(std::string_view s);

std::string & to_upper(std::string & s);
std::string & to_lower(std::string & s);
std::string to_upper_copy(std::string_view s);
std::string to_lower_copy(std::string_view s);
std::string replace(std::string_view s, std::string_view from, std::string_view to);
// replaces every listed token in a single left-to-right pass, the first listed token winning at each position
std::string replace(std::string_view s, std::initializer_list<std::pair<std::string_view, std::string_view>> pairs);
bool iequals(std::string_view s1, std::string_view s2);
std::string escape_xml(std::string_view text);
// control characters and invalid utf8 as \xNN: a remote text forges no log line nor terminal sequence
std::string escape_control(std::string_view text);
// CR, LF or NUL: what ends a header line early
bool has_line_break(std::string_view text);

std::string to_hex(uint64_t n);
std::string to_dec(uint64_t n);
std::string to_oct(uint64_t n);
std::string addr_str(const void *addr, size_t padding = 0);
std::string num_str(uint64_t num, uint16_t base);
// 0 -> 9 -> a -> z
char num_to_char(size_t num);
// hex digit value ('0'-'9', 'a'-'f', 'A'-'F'), -1 otherwise
int hex_digit(int c);

std::string hexdump(const IArray & arr, char delim);
std::string hexdump(const IArrayView & arr, char delim);
std::string hexdump(const void *mem, size_t size, char delim);
// the bytes of an undelimited hexdump, either case
sihd::util::Result<std::vector<uint8_t>> from_hex(std::string_view hex);

std::vector<std::string> hexdump_fmt(const IArray & arr, size_t cols = 8);
std::vector<std::string> hexdump_fmt(const IArrayView & arr, size_t cols = 8);
std::vector<std::string> hexdump_fmt(const void *mem, size_t size, size_t cols = 8);

std::string to_base64(const void *mem, size_t size);
std::string to_base64(const IArray & arr);
std::string to_base64(const IArrayView & arr);
std::string to_base64(std::string_view str);
// decoding ignores whitespace, accepts missing padding and non-canonical trailing bits
sihd::util::Result<std::vector<uint8_t>> from_base64(std::string_view b64);

struct SearchResult
{
        size_t distance;
        std::string word;
};

std::vector<SearchResult> search(std::span<std::string_view> list, const std::string & selection);
std::vector<SearchResult> search(std::span<const std::string> list, const std::string & selection);
std::vector<SearchResult> search(std::span<const char *> list, const std::string & selection);

std::vector<std::string>
    to_columns(std::span<std::string_view> words, size_t max_col_size, std::string_view join_with = " ");
std::vector<std::string>
    to_columns(std::span<const std::string> words, size_t max_col_size, std::string_view join_with = " ");
std::vector<std::string>
    to_columns(std::span<const char *> words, size_t max_col_size, std::string_view join_with = " ");

constexpr const char *encloses_start()
{
    return "\"'[({<";
}

constexpr const char *encloses_stop()
{
    return "\"'])}>";
}

constexpr int escape_char()
{
    return '\\';
}

bool is_char_enclose_start(int c, const char *authorized_start_enclose = encloses_start());
bool is_char_enclose_stop(int c, const char *authorized_stop_enclose = encloses_stop());

/**
 * @brief check if a char is escaped by calculating an odd number of escape '\' before the char
 *  must give the beginning pointer of string and the index of the actual char
 *
 *  example:
 * is_escaped_char("\[hello", 1) == true
 * is_escaped_char("\\[hello", 1) == true
 * is_escaped_char("\\[hello", 2) == false
 * is_escaped_char("\\\[hello", 3) == true
 */
bool is_escaped_char(const char *str, int index, int escape = escape_char());

// stopping_enclose_of('[') -> ']'
int stopping_enclose_of(int starting_enclose);

// returns the index of the next char after the enclose: ("[hello] world", 0, "[") -> 7;
// ("hello", 0, "[") -> -1 (s[0] not a closing escape); ("[hello", 0, "[") -> -2 (no end)
int stopping_enclose_index(std::string_view view,
                           int index,
                           const char *authorized_start_enclose = encloses_start(),
                           int escape = escape_char());

/**
 * find_char_not_escaped("hello ?", '?') -> 6
 * find_char_not_escaped("hello \\?", '?') -> -1
 * find_char_not_escaped("hello \\\\?", '?') -> 8
 */
int find_char_not_escaped(std::string_view view, int char_to_find, int escape = escape_char());

int find_str_not_enclosed(std::string_view origin,
                          std::string_view to_find,
                          const char *authorized_start_enclose = encloses_start(),
                          int escape = escape_char());
// remove_escape_char("hello \\? \\\\?") -> "hello ? \\?"
std::string remove_escape_char(std::string_view str, int escape = escape_char());
// remove_enclosing("'hello '(world)'") -> "hello world"
std::string remove_enclosing(std::string_view str,
                             const char *authorized_start_enclose = encloses_start(),
                             int escape = escape_char());
// unquote(" \"hello\" ") -> "hello"
std::string_view unquote(std::string_view str);

sihd::util::Result<bool> to_bool(std::string_view str);
sihd::util::Result<char> to_char(std::string_view str);
sihd::util::Result<long long> to_signed(std::string_view str, uint16_t base);
sihd::util::Result<unsigned long long> to_unsigned(std::string_view str, uint16_t base);
sihd::util::Result<float> to_float(std::string_view str, std::chars_format fmt = std::chars_format::general);
sihd::util::Result<double> to_double(std::string_view str, std::chars_format fmt = std::chars_format::general);

template <typename T>
sihd::util::Result<T> convert_from_string(std::string_view str, uint16_t base = 10)
{
    if constexpr (std::is_same_v<T, bool>)
        return to_bool(str);
    else if constexpr (std::is_same_v<T, char>)
        return to_char(str);
    else if constexpr (std::is_floating_point_v<T>)
    {
        if constexpr (std::is_same_v<T, float>)
            return to_float(str);
        else
            return to_double(str);
    }
    else
    {
        static_assert(std::is_integral_v<T>,
                      "convert_from_string supports bool, char, integral and floating point types");
        if constexpr (std::is_signed_v<T>)
        {
            auto parsed = to_signed(str, base);
            SIHD_UNEXPECTED_RETURN(parsed);
            if (std::in_range<T>(*parsed))
                return static_cast<T>(*parsed);
        }
        else if (str.starts_with('-'))
        {
            // to_unsigned wraps a negative value like strtoul: only -0 fits an unsigned type
            auto negative = to_signed(str, base);
            SIHD_UNEXPECTED_RETURN(negative);
            if (std::in_range<T>(*negative))
                return static_cast<T>(*negative);
        }
        else
        {
            auto parsed_2 = to_unsigned(str, base);
            SIHD_UNEXPECTED_RETURN(parsed_2);
            if (std::in_range<T>(*parsed_2))
                return static_cast<T>(*parsed_2);
        }
        return std::unexpected(
            Error(std::errc::result_out_of_range, "value '{}' out of range for the requested type", str));
    }
}

} // namespace sihd::util::str

#endif
