#include <windows.h>

#include <sihd/sys/SharedMemory.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Result.hpp>

using enum sihd::util::ErrorCode;
using namespace sihd::util;

namespace sihd::sys
{

SIHD_LOGGER;

namespace
{

// a view past the page-rounded mapping size is access denied: the posix fstat size refusal
Error map_view_error(const std::string & id, size_t size)
{
    const DWORD err = GetLastError();
    if (err == ERROR_ACCESS_DENIED)
        return Error(invalid_argument, "shared memory '{}' cannot attach {} bytes: {}", id, size, os::error_str(err));
    return Error(io_error, "could not map view of '{}': {}", id, os::error_str(err));
}

} // namespace

Result<void> SharedMemory::create(const std::string & id, size_t size, mode_t mode)
{
    (void)mode; // Windows uses security descriptors, not POSIX mode

    auto cleared = this->clear();
    if (!cleared)
        return cleared;

    HANDLE handle = CreateFileMappingA(INVALID_HANDLE_VALUE, // use paging file
                                       nullptr,
                                       PAGE_READWRITE,
                                       static_cast<DWORD>(size >> 32),
                                       static_cast<DWORD>(size & 0xFFFFFFFF),
                                       id.c_str());
    if (handle == nullptr)
        return std::unexpected(Error(io_error, "could not create file mapping '{}': {}", id, os::last_error_str()));
    // an existing name opens the existing mapping: the creator must not attach foreign bytes
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        CloseHandle(handle);
        return std::unexpected(Error(already_exists, "could not create file mapping '{}': already exists", id));
    }

    void *addr = MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (addr == nullptr)
    {
        auto error = Error(io_error, "could not map view of '{}': {}", id, os::last_error_str());
        CloseHandle(handle);
        return std::unexpected(std::move(error));
    }

    // HANDLE stored in the int fd field to fit the class interface
    _fd = reinterpret_cast<intptr_t>(handle);
    _addr = addr;
    _created = true;
    _id = id;
    _size = size;

    return {};
}

Result<void> SharedMemory::attach(const std::string & id, size_t size, mode_t mode)
{
    (void)mode;

    auto cleared = this->clear();
    if (!cleared)
        return cleared;

    HANDLE handle = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, id.c_str());
    if (handle == nullptr)
        return std::unexpected(Error(not_found, "could not open file mapping '{}': {}", id, os::last_error_str()));

    void *addr = MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (addr == nullptr)
    {
        auto error = map_view_error(id, size);
        CloseHandle(handle);
        return std::unexpected(std::move(error));
    }

    _fd = reinterpret_cast<intptr_t>(handle);
    _addr = addr;
    _created = false;
    _id = id;
    _size = size;

    return {};
}

Result<void> SharedMemory::attach_read_only(const std::string & id, size_t size, mode_t mode)
{
    (void)mode;

    auto cleared = this->clear();
    if (!cleared)
        return cleared;

    HANDLE handle = OpenFileMappingA(FILE_MAP_READ, FALSE, id.c_str());
    if (handle == nullptr)
        return std::unexpected(Error(not_found, "could not open file mapping '{}': {}", id, os::last_error_str()));

    void *addr = MapViewOfFile(handle, FILE_MAP_READ, 0, 0, size);
    if (addr == nullptr)
    {
        auto error = map_view_error(id, size);
        CloseHandle(handle);
        return std::unexpected(std::move(error));
    }
    _fd = reinterpret_cast<intptr_t>(handle);
    _addr = addr;
    _created = false;
    _id = id;
    _size = size;

    return {};
}

Result<void> SharedMemory::clear()
{
    bool ret = true;

    if (_addr != nullptr)
    {
        if (!UnmapViewOfFile(_addr))
            ret = false;
        _addr = nullptr;
    }

    if (_fd != -1)
    {
        HANDLE handle = reinterpret_cast<HANDLE>(static_cast<intptr_t>(_fd));
        if (!CloseHandle(handle))
            ret = false;
        _fd = -1;
        _id.clear();
    }

    _size = 0;
    _created = false;

    if (!ret)
        return std::unexpected(Error(io_error, "could not release shared memory: {}", os::last_error_str()));
    return {};
}

} // namespace sihd::sys
