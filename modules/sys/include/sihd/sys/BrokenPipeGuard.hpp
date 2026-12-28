#ifndef __SIHD_SYS_BROKENPIPEGUARD_HPP__
#define __SIHD_SYS_BROKENPIPEGUARD_HPP__

#include <sihd/sys/SigThreadBlocker.hpp>

namespace sihd::sys
{

// a write to a closed peer in the scope fails instead of killing the process, nothing to do outside unix
class BrokenPipeGuard
{
    public:
        BrokenPipeGuard();
        ~BrokenPipeGuard();

        BrokenPipeGuard(const BrokenPipeGuard &) = delete;
        BrokenPipeGuard & operator=(const BrokenPipeGuard &) = delete;

#if !defined(__SIHD_WINDOWS__) && !defined(__SIHD_EMSCRIPTEN__)

    private:
        SigThreadBlocker _blocker {SIGPIPE};
#endif
};

} // namespace sihd::sys

#endif
