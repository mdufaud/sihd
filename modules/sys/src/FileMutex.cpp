#include <cerrno>
#include <stdexcept>

#include <sihd/sys/FileMutex.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Clocks.hpp>
#include <sihd/util/Logger.hpp>

#if !defined(__SIHD_WINDOWS__)
# include <sys/file.h>
#else
# include <io.h>
# include <windows.h>
#endif

using namespace sihd::util;
namespace sihd::sys
{

SIHD_LOGGER;

namespace
{

#if !defined(__SIHD_WINDOWS__)
void flock_retry(int fd, int operation)
{
    while (flock(fd, operation) != 0)
    {
        if (errno != EINTR)
            throw std::runtime_error(os::last_error_str());
    }
}
#endif

bool filemutex_try_lock_for_ex_sh(FileMutex & mutex, Duration duration, bool shared)
{
    const Duration retry_in_ms(time::milliseconds(10));

    SteadyClock clock;
    Timestamp begin = clock.now();
    bool success;

    while (true)
    {
        success = shared ? mutex.try_lock_shared() : mutex.try_lock();
        if (success)
            break;

        Duration diff = clock.now() - begin;
        if (diff > duration)
            break;
        time::nsleep(std::min(retry_in_ms, duration - diff));
    }

    return success;
}

} // namespace

FileMutex::FileMutex(File && file)
{
    _file = std::move(file);
}

FileMutex::FileMutex(const std::string & path, bool create_file_if_not_exist)
{
    // +: a shared lock needs the read right on nfs and wine
    SIHD_UNEXPECTED_LOG(_file.open(path, create_file_if_not_exist ? "a+" : "r"));
}

FileMutex::FileMutex(FileMutex && other)
{
    *this = std::move(other);
}

FileMutex & FileMutex::operator=(FileMutex && other)
{
    this->_file = std::move(other._file);
    return *this;
}

File & FileMutex::file()
{
    return _file;
}

void FileMutex::lock()
{
    if (!_file.is_open())
        throw std::runtime_error("File is not opened");
#if !defined(__SIHD_WINDOWS__)
    flock_retry(_file.fd(), LOCK_EX);
#else
    // https://stackoverflow.com/questions/70812957/what-is-the-windows-equivalent-of-unixs-flockh-lock-sh

    // LOCK_SH = 0, LOCK_EX = LOCKFILE_EXCLUSIVE_LOCK, LOCK_NB = LOCKFILE_FAIL_IMMEDIATELY
    HANDLE handle = (HANDLE)_get_osfhandle(_file.fd());
    const DWORD allBitsSet = ~DWORD(0);
    _OVERLAPPED overlapped;
    memset(&overlapped, 0, sizeof(_OVERLAPPED));
    if (!LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK, 0, allBitsSet, allBitsSet, &overlapped))
    {
        throw std::runtime_error(os::last_error_str());
    }
#endif
}

bool FileMutex::try_lock()
{
    if (!_file.is_open())
        throw std::runtime_error("File is not opened");
#if !defined(__SIHD_WINDOWS__)
    return flock(_file.fd(), LOCK_EX | LOCK_NB) == 0;
#else
    HANDLE handle = (HANDLE)_get_osfhandle(_file.fd());
    const DWORD allBitsSet = ~DWORD(0);
    _OVERLAPPED overlapped;
    memset(&overlapped, 0, sizeof(_OVERLAPPED));
    return LockFileEx(handle,
                      LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                      0,
                      allBitsSet,
                      allBitsSet,
                      &overlapped);
#endif
}

void FileMutex::unlock()
{
    if (!_file.is_open())
        throw std::runtime_error("File is not opened");
#if !defined(__SIHD_WINDOWS__)
    if (flock(_file.fd(), LOCK_UN) != 0)
        throw std::runtime_error(os::last_error_str());
#else
    HANDLE handle = (HANDLE)_get_osfhandle(_file.fd());
    const DWORD allBitsSet = ~DWORD(0);
    _OVERLAPPED overlapped;
    memset(&overlapped, 0, sizeof(_OVERLAPPED));
    if (!UnlockFileEx(handle, 0, allBitsSet, allBitsSet, &overlapped))
    {
        throw std::runtime_error(os::last_error_str());
    }
#endif
}

void FileMutex::lock_shared()
{
    if (!_file.is_open())
        throw std::runtime_error("File is not opened");
#if !defined(__SIHD_WINDOWS__)
    flock_retry(_file.fd(), LOCK_SH);
#else
    HANDLE handle = (HANDLE)_get_osfhandle(_file.fd());
    const DWORD allBitsSet = ~DWORD(0);
    _OVERLAPPED overlapped;
    memset(&overlapped, 0, sizeof(_OVERLAPPED));
    if (!LockFileEx(handle, 0, 0, allBitsSet, allBitsSet, &overlapped))
    {
        throw std::runtime_error(os::last_error_str());
    }
#endif
}

bool FileMutex::try_lock_shared()
{
    if (!_file.is_open())
        throw std::runtime_error("File is not opened");
#if !defined(__SIHD_WINDOWS__)
    return flock(_file.fd(), LOCK_SH | LOCK_NB) == 0;
#else
    HANDLE handle = (HANDLE)_get_osfhandle(_file.fd());
    const DWORD allBitsSet = ~DWORD(0);
    _OVERLAPPED overlapped;
    memset(&overlapped, 0, sizeof(_OVERLAPPED));
    return LockFileEx(handle, LOCKFILE_FAIL_IMMEDIATELY, 0, allBitsSet, allBitsSet, &overlapped);
#endif
}

void FileMutex::unlock_shared()
{
    this->unlock();
}

bool FileMutex::try_lock_for(Duration duration)
{
    constexpr bool shared = false;
    return filemutex_try_lock_for_ex_sh(*this, duration, shared);
}

bool FileMutex::try_lock_shared_for(Duration duration)
{
    constexpr bool shared = true;
    return filemutex_try_lock_for_ex_sh(*this, duration, shared);
}

} // namespace sihd::sys
