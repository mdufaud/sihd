#ifndef __SIHD_PY_CHECKED_HPP__
#define __SIHD_PY_CHECKED_HPP__

#include <stdexcept>
#include <utility>

#include "expected_caster.hpp"

namespace sihd::py
{

namespace checked_detail
{

template <auto Method>
struct Checked;

template <typename Class, typename... Args, bool (Class::*Method)(Args...)>
struct Checked<Method>
{
        static bool call(Class & self, Args... args)
        {
            try
            {
                return (self.*Method)(std::move(args)...);
            }
            catch (const std::logic_error & error)
            {
                // the code lua gives for the same exception
                raise_error(sihd::util::Error(sihd::util::ErrorCode::unknown, error.what()));
            }
        }
};

} // namespace checked_detail

// a setter throwing std::logic_error, raising sihd.Error instead of RuntimeError
template <auto Method>
inline constexpr auto checked = &checked_detail::Checked<Method>::call;

} // namespace sihd::py

#endif
