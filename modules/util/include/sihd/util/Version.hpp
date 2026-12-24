#ifndef __SIHD_UTIL_VERSION_HPP__
#define __SIHD_UTIL_VERSION_HPP__

#include <algorithm>
#include <array>
#include <charconv>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>

#include <sihd/util/Result.hpp>
#include <sihd/util/macro.hpp>

#if !defined(SIHD_VERSION_MAJOR)
# define SIHD_VERSION_MAJOR 0
#endif

#if !defined(SIHD_VERSION_MINOR)
# define SIHD_VERSION_MINOR 0
#endif

#if !defined(SIHD_VERSION_PATCH)
# define SIHD_VERSION_PATCH 0
#endif

// a string, "-rc.1+build.5": the preprocessor would expand the macro names of a bare suffix
#if !defined(SIHD_VERSION_SUFFIX)
# define SIHD_VERSION_SUFFIX ""
#endif

#define SIHD_VERSION_STRING                                                                                            \
    __SIHD_STRINGIFY__(SIHD_VERSION_MAJOR)                                                                             \
    "." __SIHD_STRINGIFY__(SIHD_VERSION_MINOR) "." __SIHD_STRINGIFY__(SIHD_VERSION_PATCH) SIHD_VERSION_SUFFIX
// 2.34.76 -> 203476, without the suffix
#define SIHD_VERSION_NUM ((SIHD_VERSION_MAJOR * 100000) + (SIHD_VERSION_MINOR * 100) + (SIHD_VERSION_PATCH))

namespace sihd::util
{

// Semantic Versioning 2.0.0 (semver.org), limits: 64 bits per number, max_suffix_size for the identifiers.
class Version
{
    public:
        // characters of the pre-release and build identifiers together
        static constexpr size_t max_suffix_size = 128;

        Version() = default;
        explicit constexpr Version(uint64_t major, uint64_t minor = 0, uint64_t patch = 0):
            major {major},
            minor {minor},
            patch {patch}
        {
        }
        // "rc.1", "build.5", either may be empty: throws std::runtime_error when they are no SemVer identifiers
        explicit constexpr Version(uint64_t major,
                                   uint64_t minor,
                                   uint64_t patch,
                                   std::string_view prerelease,
                                   std::string_view build = {}):
            Version(major, minor, patch)
        {
            const ErrorCode code = this->_set_identifiers(prerelease, build);
            if (code != ErrorCode::none)
                throw std::runtime_error(_identifiers_error(code, prerelease, build));
        }
        // for a version the program writes: throws std::runtime_error where from_str() fails
        explicit constexpr Version(std::string_view str)
        {
            const ErrorCode code = this->_parse(str);
            if (code != ErrorCode::none)
                throw std::runtime_error(_parse_error(code, str));
        }

        // "4.0.0", "4.0.0-rc.1", "4.0.0-rc.1+build.5"; a failure keeps the version
        [[nodiscard]] Result<void> from_str(std::string_view str);
        [[nodiscard]] std::string str() const;

        [[nodiscard]] constexpr std::string_view prerelease() const
        {
            return std::string_view(_suffix.data(), _prerelease_size);
        }
        [[nodiscard]] constexpr std::string_view build() const
        {
            return std::string_view(_suffix.data() + _prerelease_size, _build_size);
        }

        // SemVer precedence: a pre-release comes before its release, the build is ignored, by == too
        constexpr std::weak_ordering operator<=>(const Version & other) const
        {
            const auto order = std::tie(major, minor, patch) <=> std::tie(other.major, other.minor, other.patch);
            return order != 0 ? order : _compare_prerelease(this->prerelease(), other.prerelease());
        }
        constexpr bool operator==(const Version & other) const { return (*this <=> other) == 0; }

        // no major() accessor: <sys/sysmacros.h> defines major(x) and minor(x) as macros
        uint64_t major = 0;
        uint64_t minor = 0;
        uint64_t patch = 0;

    private:
        static std::string _parse_error(ErrorCode code, std::string_view str);
        static std::string _identifiers_error(ErrorCode code, std::string_view prerelease, std::string_view build);

        static constexpr bool _is_numeric(std::string_view text)
        {
            return !text.empty() && text.find_first_not_of("0123456789") == std::string_view::npos;
        }

        static constexpr bool _has_leading_zero(std::string_view text)
        {
            return _is_numeric(text) && text.size() > 1 && text.front() == '0';
        }

        static constexpr std::string_view _take_identifier(std::string_view & text)
        {
            const std::string_view identifier = text.substr(0, text.find('.'));
            text.remove_prefix(std::min(text.size(), identifier.size() + 1));
            return identifier;
        }

        static constexpr bool _is_build(std::string_view text)
        {
            constexpr std::string_view allowed = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-.";
            return !text.empty() && text.find_first_not_of(allowed) == std::string_view::npos && !text.starts_with('.')
                   && !text.ends_with('.') && !text.contains("..");
        }

        static constexpr bool _is_prerelease(std::string_view text)
        {
            if (!_is_build(text))
                return false;
            while (!text.empty())
            {
                if (_has_leading_zero(_take_identifier(text)))
                    return false;
            }
            return true;
        }

        static constexpr ErrorCode _parse_number(std::string_view text, uint64_t & number)
        {
            if (!_is_numeric(text) || _has_leading_zero(text))
                return ErrorCode::invalid_argument;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), number);
            return parsed.ec == std::errc::result_out_of_range ? ErrorCode::overflow : ErrorCode::none;
        }

        static constexpr std::strong_ordering _compare_identifier(std::string_view left, std::string_view right)
        {
            const bool left_numeric = _is_numeric(left);
            const bool right_numeric = _is_numeric(right);
            if (left_numeric != right_numeric)
                return right_numeric <=> left_numeric;
            // no leading zero: the longer number is the greater one, whatever its size
            if (left_numeric && left.size() != right.size())
                return left.size() <=> right.size();
            return left <=> right;
        }

        static constexpr std::strong_ordering _compare_prerelease(std::string_view left, std::string_view right)
        {
            if (left.empty() || right.empty())
                return left.empty() <=> right.empty();
            while (!left.empty() && !right.empty())
            {
                const auto order = _compare_identifier(_take_identifier(left), _take_identifier(right));
                if (order != 0)
                    return order;
            }
            return right.empty() <=> left.empty();
        }

        constexpr ErrorCode _set_identifiers(std::string_view prerelease, std::string_view build)
        {
            if ((!prerelease.empty() && !_is_prerelease(prerelease)) || (!build.empty() && !_is_build(build)))
                return ErrorCode::invalid_argument;
            if (prerelease.size() + build.size() > max_suffix_size)
                return ErrorCode::overflow;
            std::ranges::copy(build, std::ranges::copy(prerelease, _suffix.begin()).out);
            _prerelease_size = prerelease.size();
            _build_size = build.size();
            return ErrorCode::none;
        }

        constexpr ErrorCode _parse(std::string_view str)
        {
            constexpr size_t npos = std::string_view::npos;
            const size_t build_pos = str.find('+');
            const std::string_view precedence = str.substr(0, build_pos);
            const size_t prerelease_pos = precedence.find('-');
            const std::string_view numbers = precedence.substr(0, prerelease_pos);
            const size_t minor_pos = numbers.find('.');
            const size_t patch_pos = minor_pos == npos ? npos : numbers.find('.', minor_pos + 1);
            if (patch_pos == npos)
                return ErrorCode::invalid_argument;

            const std::string_view build = build_pos == npos ? "" : str.substr(build_pos + 1);
            const std::string_view prerelease = prerelease_pos == npos ? "" : precedence.substr(prerelease_pos + 1);
            if ((build_pos != npos && build.empty()) || (prerelease_pos != npos && prerelease.empty()))
                return ErrorCode::invalid_argument;

            Version parsed;
            const std::array codes {
                _parse_number(numbers.substr(0, minor_pos), parsed.major),
                _parse_number(numbers.substr(minor_pos + 1, patch_pos - minor_pos - 1), parsed.minor),
                _parse_number(numbers.substr(patch_pos + 1), parsed.patch),
                parsed._set_identifiers(prerelease, build),
            };
            for (const ErrorCode code : codes)
            {
                if (code != ErrorCode::none)
                    return code;
            }

            *this = parsed;
            return ErrorCode::none;
        }

        // the pre-release then the build, inline: a std::string member could not be a constexpr variable
        std::array<char, max_suffix_size> _suffix {};
        size_t _prerelease_size = 0;
        size_t _build_size = 0;
};

// not inline: the macros may differ between translation units
constexpr Version sihd_version {SIHD_VERSION_STRING};

} // namespace sihd::util

#endif
