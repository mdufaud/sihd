#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <shlobj.h>
#include <sys/stat.h>
#include <windows.h>
#include <winioctl.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>

#include <fmt/ranges.h>

#include <sihd/sys/env.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/Timestamp.hpp>
#include <sihd/util/str.hpp>

#include "internal/drive_type.hpp"

using enum sihd::util::ErrorCode;
using namespace sihd::util;

namespace sihd::sys::fs
{

SIHD_NEW_LOGGER("sihd::sys::fs");

namespace
{

struct CopyProgressCtx
{
        const std::function<bool(uint64_t, uint64_t)> *progress;
        std::exception_ptr exception;
};

// FILETIME counts 100ns intervals since 1601-01-01; 0 means the field is not tracked
Timestamp filetime_to_ts(int64_t filetime)
{
    if (filetime == 0)
        return Timestamp(0);
    return os::filetime_to_timestamp(static_cast<uint64_t>(filetime));
}

COPYFILE2_MESSAGE_ACTION CALLBACK copy_progress_cb(const COPYFILE2_MESSAGE *message, PVOID context)
{
    auto *ctx = (CopyProgressCtx *)context;
    if (message->Type == COPYFILE2_CALLBACK_CHUNK_FINISHED && ctx->progress && *ctx->progress)
    {
        const auto & chunk = message->Info.ChunkFinished;
        const uint64_t transferred = chunk.uliTotalBytesTransferred.QuadPart;
        const uint64_t total = chunk.uliTotalFileSize.QuadPart;
        // an exception must not unwind through CopyFile2: cancel, then rethrow from the caller
        try
        {
            if (!(*ctx->progress)(transferred, total))
                return COPYFILE2_PROGRESS_CANCEL; // CopyFile2 then removes the partial destination
        }
        catch (...)
        {
            ctx->exception = std::current_exception();
            return COPYFILE2_PROGRESS_CANCEL;
        }
    }
    return COPYFILE2_PROGRESS_CONTINUE;
}

MountType drive_type_to_mount(UINT type)
{
    switch (internal::media_type_from_native(type))
    {
        case windows_::volume::MediaType::remote:
            return MountType::network;
        case windows_::volume::MediaType::ramdisk:
            return MountType::ram;
        case windows_::volume::MediaType::cdrom:
            return MountType::readonly;
        case windows_::volume::MediaType::fixed:
        case windows_::volume::MediaType::removable:
            return MountType::local;
        default:
            return MountType::unknown;
    }
}

// SHGetKnownFolderPath with KF_FLAG_DONT_VERIFY: the path is returned even when it doesn't exist
std::string known_folder(REFKNOWNFOLDERID folder_id)
{
    PWSTR wide = nullptr;
    if (::SHGetKnownFolderPath(folder_id, KF_FLAG_DONT_VERIFY, nullptr, &wide) != S_OK)
        return "";
    std::string path;
    const int size = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (size > 1)
    {
        path.resize(size - 1);
        ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, path.data(), size, nullptr, nullptr);
    }
    ::CoTaskMemFree(wide);
    return path;
}

std::string env_str(const char *name)
{
    return env::get(name).value_or("");
}

std::string roaming_folder()
{
    std::string path = known_folder(FOLDERID_RoamingAppData);
    return path.empty() ? env_str("APPDATA") : path;
}

} // namespace

std::string home_path()
{
    const std::optional<std::string> drive = env::get("HOMEDRIVE");
    const std::optional<std::string> path = env::get("HOMEPATH");
    if (!drive.has_value() || !path.has_value())
        return "";
    return combine(*drive, *path);
}

std::string config_path()
{
    return roaming_folder();
}

std::string data_path()
{
    return roaming_folder();
}

std::string cache_path()
{
    std::string path = known_folder(FOLDERID_LocalAppData);
    return path.empty() ? env_str("LOCALAPPDATA") : path;
}

std::string download_path()
{
    std::string path = known_folder(FOLDERID_Downloads);
    if (path.empty())
    {
        const std::optional<std::string> profile = env::get("USERPROFILE");
        if (profile.has_value())
            path = combine(*profile, "Downloads");
    }
    return path;
}

bool exists(ZStringView path)
{
    return _access(path.c_str(), 0) == 0;
}

bool is_readable(ZStringView path)
{
    return _access(path.c_str(), 04) == 0;
}

bool is_writable(ZStringView path)
{
    return _access(path.c_str(), 02) == 0;
}

bool is_executable(ZStringView path)
{
    return _access(path.c_str(), 04) == 0;
}

Result<FileTimes> times(ZStringView path)
{
    HANDLE handle = CreateFileA(path.c_str(),
                                // query access: metadata does not need read rights
                                0,
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr,
                                OPEN_EXISTING,
                                // backup semantics lets directories open too
                                FILE_FLAG_BACKUP_SEMANTICS,
                                nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return std::unexpected(Error(io_error, "could not open '{}': {}", path, os::last_error_str()));
    FILE_BASIC_INFO info;
    const BOOL ok = GetFileInformationByHandleEx(handle, FileBasicInfo, &info, sizeof(info));
    CloseHandle(handle);
    if (!ok)
        return std::unexpected(Error(io_error, "could not query times of '{}': {}", path, os::last_error_str()));
    FileTimes ret;
    ret.creation = filetime_to_ts(info.CreationTime.QuadPart);
    ret.access = filetime_to_ts(info.LastAccessTime.QuadPart);
    ret.write = filetime_to_ts(info.LastWriteTime.QuadPart);
    return ret;
}

Timestamp last_write(ZStringView path)
{
    return times(path).value_or(FileTimes()).write;
}

Result<uint64_t> file_size(ZStringView path)
{
    struct _stat64 s;
    if (::_stat64(path.c_str(), &s) != 0)
        return std::unexpected(Error::from_errno("could not stat '{}'", path));
    return s.st_size;
}

std::string tmp_path()
{
    try
    {
        return std::filesystem::temp_directory_path().string();
    }
    catch ([[maybe_unused]] const std::filesystem::filesystem_error & e)
    {
    }
    const std::optional<std::string> tmp_path = env::get("Temp");
    return tmp_path.value_or("C:\\Windows\\TEMP\\");
}

Result<std::string> make_tmp_directory(const std::string & prefix)
{
    std::error_code ec;
    auto tmp_path = std::filesystem::temp_directory_path(ec);
    if (ec)
    {
        return std::unexpected(Error(ec, "could not resolve the temp directory: {}", ec.message()));
    }
    // like mkdtemp on unix: the random characters are appended to the prefix path
    const std::string base = prefix.empty() ? ensure_separation(tmp_path.string()) : prefix;
    for (int attempt = 0; attempt < 8; ++attempt)
    {
        const std::string path = base + str::generate_random_printable(8);
        // make_directory reports success on an existing path: only a fresh _mkdir owns it
        if (_mkdir(path.c_str()) != 0)
        {
            if (errno != EEXIST)
                return std::unexpected(Error::from_errno("could not make directory '{}'", path));
            continue;
        }
        return path;
    }
    return std::unexpected(Error(io_error, "could not make a temporary directory in '{}'", base));
}

Result<void> make_directory(ZStringView path, unsigned int mode)
{
    if (is_dir(path))
        return {};
    if (path.empty())
        return std::unexpected(Error(invalid_argument, "empty path"));
    (void)mode;
    if (_mkdir(path.c_str()) != 0)
    {
        return std::unexpected(Error::from_errno("could not make directory '{}'", path));
    }
    return {};
}

std::vector<std::string> children(const std::string & path)
{
    std::vector<std::string> ret;

    std::error_code ec;
    const auto options = std::filesystem::directory_options::skip_permission_denied;
    std::filesystem::directory_iterator it {path, options, ec};
    std::filesystem::directory_iterator end;

    while (it != end)
    {
        // match the posix contract: basename only, trailing separator for directories
        std::string name = it->path().filename().string();
        if (it->is_directory(ec))
            name += sep_str();
        ret.push_back(name);
        it = it.increment(ec);
    }

    return ret;
}

namespace
{

// junctions, directory links and other reparse points lead outside of the tree
bool is_reparse_point(const std::string & path)
{
    const DWORD attributes = GetFileAttributesA(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

void get_recursive_children(const std::string & path,
                            std::vector<std::string> & children,
                            uint32_t current_depth,
                            uint32_t max_depth,
                            bool enter_reparse_points)
{
    if (max_depth > 0 && current_depth >= max_depth)
        return;

    std::error_code ec;
    const auto options = std::filesystem::directory_options::skip_permission_denied;
    std::filesystem::directory_iterator it {path, options, ec};
    const std::filesystem::directory_iterator end;

    while (it != end)
    {
        const std::string childpath = it->path().string();
        if ((enter_reparse_points || !is_reparse_point(childpath)) && it->is_directory(ec)
            && it->is_symlink(ec) == false)
        {
            children.push_back(childpath + sep_str());
            get_recursive_children(childpath, children, current_depth + 1, max_depth, enter_reparse_points);
        }
        else
        {
            children.push_back(childpath);
        }
        it = it.increment(ec);
    }
}

} // namespace

std::vector<std::string> recursive_children(const std::string & path, uint32_t max_depth)
{
    std::vector<std::string> ret;
    uint32_t current_depth = 0;
    get_recursive_children(path, ret, current_depth, max_depth, true);
    return ret;
}

Result<void> remove_directories(const std::string & path)
{
    std::string root = path;
    // "C:\\" keeps its separator: "C:" is the current directory of the drive
    while (root.size() > 1 && (root.back() == sep() || root.back() == '/') && root[root.size() - 2] != ':')
        root.pop_back();
    if (is_symlink(root) || is_reparse_point(root))
        return std::unexpected(Error(invalid_argument, "'{}' is a link", path));

    std::vector<std::string> children;
    get_recursive_children(root, children, 0, 0, false);
    Result<void> res = {};
    for (auto it = children.rbegin(); it != children.rend(); ++it)
    {
        // a junction or a link to a directory is removed as a directory, even dangling: its target is kept
        const DWORD attributes = GetFileAttributesA(it->c_str());
        const bool directory = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        auto removed = directory ? remove_directory(*it) : remove_file(*it);
        if (!removed && res)
            res = std::move(removed);
    }
    return res;
}

Result<void> truncate(ZStringView path, int64_t size)
{
    int fd = _open(path.c_str(), _O_WRONLY);
    if (fd < 0)
    {
        return std::unexpected(Error::from_errno("could not open '{}' for truncating", path));
    }
    errno_t rc = _chsize_s(fd, size);
    _close(fd);
    if (rc != 0)
        return std::unexpected(Error(error_errno(rc),
                                     "could not truncate '{}' to {} bytes: {}",
                                     path,
                                     size,
                                     std::generic_category().message(rc)));
    return {};
}

Result<void> copy_file(const std::string & from,
                       const std::string & to,
                       const std::function<bool(uint64_t, uint64_t)> & progress)
{
    // copied beside the destination then moved over it: a failed copy keeps the old one, a link is followed as cp
    const std::string resolved = is_symlink(to) ? realpath(to) : "";
    const std::string target = resolved.empty() ? to : resolved;
    const std::wstring wfrom = str::to_wstr(from);
    const std::wstring wto = str::to_wstr(target);
    // moving the copy over the source itself would succeed
    std::error_code same_error;
    if (std::filesystem::equivalent(std::filesystem::path(wfrom), std::filesystem::path(wto), same_error))
        return std::unexpected(Error(invalid_argument, "'{}' and '{}' are the same file", from, to));
    const std::string target_dir = parent(target);
    const std::wstring wdir = str::to_wstr(target_dir.empty() ? "." : target_dir);
    std::array<wchar_t, MAX_PATH> wtmp {};
    if (::GetTempFileNameW(wdir.c_str(), L"sih", 0, wtmp.data()) == 0)
        return std::unexpected(
            Error(io_error, "could not create a temporary copy of '{}': {}", to, os::last_error_str()));
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x0602
    CopyProgressCtx ctx {progress ? &progress : nullptr, nullptr};

    COPYFILE2_EXTENDED_PARAMETERS params {};
    params.dwSize = sizeof(params);
    params.pProgressRoutine = &copy_progress_cb;
    params.pvCallbackContext = &ctx;

    const HRESULT hr = ::CopyFile2(wfrom.c_str(), wtmp.data(), &params);
    if (FAILED(hr))
    {
        ::DeleteFileW(wtmp.data());
        if (ctx.exception)
            std::rethrow_exception(ctx.exception);
        if (hr == HRESULT_FROM_WIN32(ERROR_REQUEST_ABORTED))
            return std::unexpected(Error(interrupted, "copy '{}' cancelled", from));
        return std::unexpected(
            Error(io_error, "could not copy '{}' to '{}': CopyFile2 0x{:08x}", from, to, (unsigned long)hr));
    }
#else
    // SDK without the CopyFile2 declarations (Win7-era): no progress support
    (void)progress;
    if (::CopyFileW(wfrom.c_str(), wtmp.data(), FALSE) == 0)
    {
        auto error = Error(io_error, "could not copy '{}' to '{}': {}", from, to, os::last_error_str());
        ::DeleteFileW(wtmp.data());
        return std::unexpected(std::move(error));
    }
#endif
    if (::MoveFileExW(wtmp.data(), wto.c_str(), MOVEFILE_REPLACE_EXISTING) == 0)
    {
        auto error = Error(io_error, "could not replace '{}': {}", to, os::last_error_str());
        ::DeleteFileW(wtmp.data());
        return std::unexpected(std::move(error));
    }
    return {};
}

// the C rename refuses an existing destination, posix replaces it
Result<void> rename(ZStringView from, ZStringView to)
{
    if (::MoveFileExA(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) == 0)
        return std::unexpected(Error(io_error, "could not rename '{}' to '{}': {}", from, to, os::last_error_str()));
    return {};
}

std::string realpath(ZStringView path)
{
    // POSIX realpath requires every component to exist and resolves symlinks: keep that contract
    if (!fs::exists(path))
        return "";
    HANDLE handle = CreateFileA(path.c_str(),
                                // query access: metadata does not need read rights
                                0,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr,
                                OPEN_EXISTING,
                                // backup semantics lets directories open too, the kernel resolves reparse points
                                FILE_FLAG_BACKUP_SEMANTICS,
                                nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return "";
    char resolved[PATH_MAX];
    const DWORD len = GetFinalPathNameByHandleA(handle, resolved, PATH_MAX, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(handle);
    if (len == 0 || len >= PATH_MAX)
        return "";
    // the answer carries a \\?\ device prefix, the callers compare plain drive-letter or \\server paths
    std::string ret = resolved;
    constexpr std::string_view unc_prefix = "\\\\?\\UNC\\";
    constexpr std::string_view device_prefix = "\\\\?\\";
    if (ret.starts_with(unc_prefix))
        ret.replace(0, unc_prefix.size(), "\\\\");
    else if (ret.starts_with(device_prefix))
        ret.erase(0, device_prefix.size());
    return ret;
}

Result<void> chdir(ZStringView path)
{
    if (::_chdir(path.c_str()) != 0)
    {
        return std::unexpected(Error::from_errno("could not chdir to '{}'", path));
    }
    return {};
}

MountType mount_type([[maybe_unused]] const std::string & path)
{
    // UNC path (\\server\share) is always a network mount
    if (path.size() >= 2 && (path[0] == '\\' || path[0] == '/') && (path[1] == '\\' || path[1] == '/'))
        return MountType::network;

    // GetVolumePathNameA resolves a nonexistent path to its drive root (local): unresolvable must be unknown
    if (!exists(path))
        return MountType::unknown;

    char root[MAX_PATH];
    if (GetVolumePathNameA(path.c_str(), root, sizeof(root)) == 0)
        return MountType::unknown;

    return drive_type_to_mount(GetDriveTypeA(root));
}

StorageMedium storage_medium([[maybe_unused]] const std::string & path)
{
    // no rotational backing for these (or backing is a loop file)
    const MountType type = mount_type(path);
    if (type == MountType::network || type == MountType::ram || type == MountType::readonly)
        return StorageMedium::unknown;

    char root[MAX_PATH];
    if (GetVolumePathNameA(path.c_str(), root, sizeof(root)) == 0)
        return StorageMedium::unknown;

    // \\.\X: addressing the volume by its drive letter
    std::string volume_path = fmt::format("\\\\.\\{}:", root[0]);
    HANDLE volume = CreateFileA(volume_path.c_str(),
                                0,
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr,
                                OPEN_EXISTING,
                                0,
                                nullptr);
    if (volume == INVALID_HANDLE_VALUE)
        return StorageMedium::unknown;

    StorageMedium ret = StorageMedium::unknown;
    VOLUME_DISK_EXTENTS extents;
    DWORD bytes = 0;
    if (DeviceIoControl(volume,
                        IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,
                        nullptr,
                        0,
                        &extents,
                        sizeof(extents),
                        &bytes,
                        nullptr)
        && extents.NumberOfDiskExtents > 0)
    {
        std::string disk_path = fmt::format("\\\\.\\PhysicalDrive{}", extents.Extents[0].DiskNumber);
        HANDLE disk = CreateFileA(disk_path.c_str(),
                                  0,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr,
                                  OPEN_EXISTING,
                                  0,
                                  nullptr);
        if (disk != INVALID_HANDLE_VALUE)
        {
            STORAGE_PROPERTY_QUERY query {};
            query.PropertyId = StorageDeviceSeekPenaltyProperty;
            query.QueryType = PropertyStandardQuery;
            DEVICE_SEEK_PENALTY_DESCRIPTOR desc {};
            if (DeviceIoControl(disk,
                                IOCTL_STORAGE_QUERY_PROPERTY,
                                &query,
                                sizeof(query),
                                &desc,
                                sizeof(desc),
                                &bytes,
                                nullptr))
            {
                ret = desc.IncursSeekPenalty ? StorageMedium::hdd : StorageMedium::ssd;
            }
            CloseHandle(disk);
        }
    }

    CloseHandle(volume);
    return ret;
}

Result<uint64_t> free_space(const std::string & path)
{
    ULARGE_INTEGER free_bytes;
    if (!GetDiskFreeSpaceExA(path.c_str(), &free_bytes, nullptr, nullptr))
        return std::unexpected(Error(io_error, "could not query free space of '{}': {}", path, os::last_error_str()));
    return free_bytes.QuadPart;
}

Result<uint64_t> total_space(const std::string & path)
{
    ULARGE_INTEGER total_bytes;
    if (!GetDiskFreeSpaceExA(path.c_str(), nullptr, &total_bytes, nullptr))
        return std::unexpected(Error(io_error, "could not query total space of '{}': {}", path, os::last_error_str()));
    return total_bytes.QuadPart;
}

std::vector<MountEntry> mounts()
{
    std::vector<MountEntry> ret;
    const DWORD drives = GetLogicalDrives();
    for (char letter = 'A'; letter <= 'Z'; ++letter)
    {
        if (!(drives & (1u << (letter - 'A'))))
            continue;
        const std::string root = fmt::format("{}:\\", letter);
        const UINT type = GetDriveTypeA(root.c_str());
        if (type == DRIVE_UNKNOWN || type == DRIVE_NO_ROOT_DIR)
            continue;
        char fs_name[MAX_PATH + 1] = {};
        GetVolumeInformationA(root.c_str(), nullptr, 0, nullptr, nullptr, nullptr, fs_name, sizeof(fs_name));
        ret.push_back({root, root, fs_name, drive_type_to_mount(type)});
    }
    return ret;
}

} // namespace sihd::sys::fs
