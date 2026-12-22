#ifndef __SIHD_SYS_TEST_SCOPEDENV_HPP__
#define __SIHD_SYS_TEST_SCOPEDENV_HPP__

#include <optional>
#include <string>

#include <sihd/sys/env.hpp>

namespace test
{

struct ScopedEnv
{
        ScopedEnv(const std::string & name, const std::optional<std::string> & value): _name(name)
        {
            _previous = sihd::sys::env::get(name);
            if (value.has_value())
                (void)sihd::sys::env::set(name, *value);
            else
                (void)sihd::sys::env::unset(name);
        }

        ~ScopedEnv()
        {
            if (_previous.has_value())
                (void)sihd::sys::env::set(_name, *_previous);
            else
                (void)sihd::sys::env::unset(_name);
        }

        ScopedEnv(const ScopedEnv &) = delete;
        ScopedEnv & operator=(const ScopedEnv &) = delete;

        std::string _name;
        std::optional<std::string> _previous;
};

} // namespace test

#endif
