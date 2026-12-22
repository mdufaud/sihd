#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#if defined(__linux__)
# include <sys/sendfile.h>
#endif

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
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

#if defined(__SIHD_LINUX__) && !defined(__SIHD_EMSCRIPTEN__)
# include <sys/statfs.h>
# include <sys/sysmacros.h>

# include <linux/magic.h>
#endif

// statx is declared by glibc >= 2.28 and musl >= 1.1.24; bionic/emscripten lack it
#if defined(__linux__) && defined(STATX_BTIME) && !defined(__SIHD_ANDROID__) && !defined(__SIHD_EMSCRIPTEN__)
# define SIHD_FS_HAS_STATX
#endif

// newer kernel headers lack the newer pseudo-filesystem magic numbers
#ifndef DEVTMPFS_MAGIC
# define DEVTMPFS_MAGIC 0x45858651
#endif
#ifndef MQUEUE_MAGIC
# define MQUEUE_MAGIC 0x19800202
#endif
#ifndef CONFIGFS_MAGIC
# define CONFIGFS_MAGIC 0x62656570
#endif
#ifndef FUSE_CTL_SUPER_MAGIC
# define FUSE_CTL_SUPER_MAGIC 0x65735543
#endif
#ifndef TRACEFS_MAGIC
# define TRACEFS_MAGIC 0x74726163
#endif
#ifndef CGROUP2_SUPER_MAGIC
# define CGROUP2_SUPER_MAGIC 0x63677270
#endif
#ifndef BPF_FS_MAGIC
# define BPF_FS_MAGIC 0xcafe4a11
#endif
#ifndef NSFS_MAGIC
# define NSFS_MAGIC 0x6e736673
#endif
#ifndef EFIVARFS_MAGIC
# define EFIVARFS_MAGIC 0xde5e81e4
#endif

#if defined(__SIHD_LINUX__)
# include <mntent.h>
#endif

using enum sihd::util::ErrorCode;
using namespace sihd::util;

namespace sihd::sys::fs
{

SIHD_NEW_LOGGER("sihd::sys::fs");

namespace
{

enum class CopyResult
{
    done,
    unsupported,
    cancelled,
};

// copy_file_range/sendfile accept at most this many bytes per call
constexpr size_t range_chunk_max = 0x7ffff000;

bool do_stat(const std::string & path, struct stat *s)
{
    return ::stat(path.c_str(), s) == 0;
}

#if defined(SIHD_FS_HAS_STATX)

Timestamp statx_timestamp_to_ts(const struct statx_timestamp & ts)
{
    // statx seconds are 64-bit even on 32-bit platforms where time_t is long
    return Timestamp(timespec {(time_t)ts.tv_sec, (long)ts.tv_nsec});
}

#endif

Result<void> write_full(int fd, const char *data, size_t size)
{
    while (size > 0)
    {
        ssize_t bytes = ::write(fd, data, size);
        if (bytes < 0)
        {
            if (errno == EINTR)
                continue;
            return std::unexpected(Error::from_errno("copy_file: write"));
        }
        data += bytes;
        size -= (size_t)bytes;
    }
    return {};
}

template <typename CopyChunk>
Result<CopyResult>
    kernel_copy_loop(CopyChunk copy_chunk, uint64_t total, const std::function<bool(uint64_t, uint64_t)> & progress)
{
    uint64_t transferred = 0;
    while (transferred < total)
    {
        ssize_t bytes = copy_chunk(static_cast<size_t>(std::min<uint64_t>(total - transferred, range_chunk_max)));
        if (bytes < 0)
        {
            if (errno == EINTR)
                continue;

            // these leave the fd offsets usable for the next strategy
            if (errno == EINVAL || errno == ENOSYS || errno == EXDEV || errno == EOPNOTSUPP)
                return CopyResult::unsupported;
            return std::unexpected(Error::from_errno("copy_file: kernel copy"));
        }
        if (bytes == 0)
        {
            // the source shrank under fstat; do not report a short copy as done
            return std::unexpected(Error(io_error, "copy_file: source shortened during copy"));
        }
        transferred += static_cast<uint64_t>(bytes);
        if (progress && !progress(transferred, total))
            return CopyResult::cancelled;
    }
    return CopyResult::done;
}

Result<CopyResult> read_write_copy_loop(int in_fd,
                                        int out_fd,
                                        uint64_t total,
                                        const std::function<bool(uint64_t, uint64_t)> & progress)
{
    std::vector<char> buf(256 * 1024);
    uint64_t transferred = 0;
    for (;;)
    {
        ssize_t bytes = ::read(in_fd, buf.data(), buf.size());
        if (bytes < 0)
        {
            if (errno == EINTR)
                continue;
            return std::unexpected(Error::from_errno("copy_file: read"));
        }
        if (bytes == 0)
            return CopyResult::done;
        auto written = write_full(out_fd, buf.data(), (size_t)bytes);
        SIHD_UNEXPECTED_RETURN(written);
        transferred += static_cast<uint64_t>(bytes);
        if (progress && !progress(transferred, total))
            return CopyResult::cancelled;
    }
}

#if defined(__linux__)

Result<CopyResult>
    kernel_copy(int in_fd, int out_fd, uint64_t total, const std::function<bool(uint64_t, uint64_t)> & progress)
{
    // bionic declares copy_file_range only from API 30
# if !defined(__ANDROID__) || __ANDROID_API__ >= 30
    auto result = kernel_copy_loop(
        [&](size_t chunk) { return ::copy_file_range(in_fd, nullptr, out_fd, nullptr, chunk, 0); },
        total,
        progress);
    if (!result || *result != CopyResult::unsupported)
        return result;
# endif
    // copy_file_range wants a regular file on the same mount; sendfile covers more
    return kernel_copy_loop([&](size_t chunk) { return ::sendfile(out_fd, in_fd, nullptr, chunk); }, total, progress);
}

#endif

// a file system without d_type reports DT_UNKNOWN: a link is not followed, as for DT_LNK
bool is_dir_entry(const std::string & entry_path, unsigned char type)
{
    if (type != DT_UNKNOWN)
        return type == DT_DIR;
    return is_dir(entry_path) && !is_symlink(entry_path);
}

// takes the descriptor: the walk stays in the tree when a directory is swapped for a link meanwhile
void remove_children(int fd, const std::string & path, Result<void> & res)
{
    DIR *dir_ptr = ::fdopendir(fd);
    if (dir_ptr == nullptr)
    {
        if (res)
            res = std::unexpected(Error::from_errno("could not read directory '{}'", path));
        ::close(fd);
        return;
    }

    std::vector<std::string> names;
    while (const struct dirent *dirent = ::readdir(dir_ptr))
    {
        if (strcmp(dirent->d_name, ".") != 0 && strcmp(dirent->d_name, "..") != 0)
            names.emplace_back(dirent->d_name);
    }

    for (const std::string & name : names)
    {
        const std::string child_path = combine(path, name);
        struct stat s;
        const bool is_directory = ::fstatat(fd, name.c_str(), &s, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(s.st_mode);
        if (is_directory)
        {
            const int child_fd = ::openat(fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (child_fd >= 0)
                remove_children(child_fd, child_path, res);
        }
        if (::unlinkat(fd, name.c_str(), is_directory ? AT_REMOVEDIR : 0) != 0 && res)
        {
            const std::string_view kind = is_directory ? "directory" : "file";
            res = std::unexpected(Error::from_errno("could not remove {} '{}'", kind, child_path));
        }
    }
    ::closedir(dir_ptr);
}

void get_recursive_children(const std::string & path,
                            std::vector<std::string> & children,
                            uint32_t current_depth,
                            uint32_t max_depth)
{
    if (max_depth > 0 && current_depth >= max_depth)
        return;

    DIR *dir_ptr;
    struct dirent *dirent;
    if ((dir_ptr = opendir(path.c_str())) != NULL)
    {
        while ((dirent = readdir(dir_ptr)) != NULL)
        {
            if (strcmp(dirent->d_name, ".") == 0 || strcmp(dirent->d_name, "..") == 0)
                continue;
            std::string childpath = combine(path, dirent->d_name);
            if (is_dir_entry(childpath, dirent->d_type))
            {
                children.push_back(childpath + sep_str());
                get_recursive_children(childpath, children, current_depth + 1, max_depth);
            }
            else
            {
                children.push_back(childpath);
            }
        }
        closedir(dir_ptr);
    }
}

#if defined(__SIHD_LINUX__) && !defined(__SIHD_ANDROID__) && !defined(__SIHD_EMSCRIPTEN__)

StorageMedium read_rotational(const std::string & sysfs_dir)
{
    std::ifstream file(sysfs_dir + "/queue/rotational");
    char chr;
    if (file.is_open() && file.get(chr))
        return chr == '1' ? StorageMedium::hdd : StorageMedium::ssd;
    return StorageMedium::unknown;
}

StorageMedium storage_medium_from_devnum(dev_t st_dev)
{
    // /sys/dev/block/<maj>:<min>: a partition reads queue/rotational through its parent disk (dm/LVM best-effort)
    const std::string base = fmt::format("/sys/dev/block/{}:{}", major(st_dev), minor(st_dev));
    StorageMedium ret = read_rotational(base);
    if (ret == StorageMedium::unknown)
        ret = read_rotational(base + "/..");
    return ret;
}

#endif

std::string home_subpath(std::string_view sub)
{
    const std::string home = home_path();
    return home.empty() ? "" : combine(home, sub);
}

// XDG base-dir spec: the variable wins only when it holds an absolute path
std::string xdg_path(const char *var, std::string_view default_under_home)
{
    const std::optional<std::string> from_env = env::get(var);
    if (from_env.has_value() && is_absolute(*from_env))
        return *from_env;
    return home_subpath(default_under_home);
}

// XDG user-dirs spec: 'XDG_...="$HOME/..."' lines of user-dirs.dirs
std::string user_dirs_path(std::string_view key)
{
    const std::string config_dir = xdg_path("XDG_CONFIG_HOME", ".config");
    if (config_dir.empty())
        return "";
    const auto content = read_all(combine(config_dir, "user-dirs.dirs"));
    if (!content.has_value())
        return "";
    const std::string home = home_path();

    for (const std::string & line : str::split(content.value(), '\n'))
    {
        const auto [line_key, line_value] = str::split_pair(line, "=");
        if (str::trim(line_key) != key)
            continue;
        std::string dir(str::trim(line_value));
        if (dir.size() >= 2 && dir.front() == '"' && dir.back() == '"')
            dir = dir.substr(1, dir.size() - 2);
        if (str::starts_with(dir, "$HOME"))
        {
            if (home.empty())
                continue;
            dir.replace(0, 5, home);
        }
        if (!dir.empty() && is_absolute(dir))
            return dir;
    }
    return "";
}

} // namespace

std::string home_path()
{
    return env::get("HOME").value_or("");
}

std::string config_path()
{
    return xdg_path("XDG_CONFIG_HOME", ".config");
}

std::string data_path()
{
    return xdg_path("XDG_DATA_HOME", ".local/share");
}

std::string cache_path()
{
    return xdg_path("XDG_CACHE_HOME", ".cache");
}

std::string download_path()
{
    const std::string dir = user_dirs_path("XDG_DOWNLOAD_DIR");
    return dir.empty() ? home_subpath("Downloads") : dir;
}

bool exists(ZStringView path)
{
    return access(path.c_str(), F_OK) == 0;
}

bool is_readable(ZStringView path)
{
    return access(path.c_str(), R_OK) == 0;
}

bool is_writable(ZStringView path)
{
    return access(path.c_str(), W_OK) == 0;
}

bool is_executable(ZStringView path)
{
    return access(path.c_str(), X_OK) == 0;
}

Result<FileTimes> times(ZStringView path)
{
#if defined(SIHD_FS_HAS_STATX)
    struct statx stx;
    if (::statx(AT_FDCWD, path.c_str(), 0, STATX_BASIC_STATS | STATX_BTIME, &stx) != 0)
        return std::unexpected(Error::from_errno("could not stat '{}'", path));
    FileTimes ret;
    if (stx.stx_mask & STATX_BTIME)
        ret.creation = statx_timestamp_to_ts(stx.stx_btime);
    if (stx.stx_mask & STATX_ATIME)
        ret.access = statx_timestamp_to_ts(stx.stx_atime);
    if (stx.stx_mask & STATX_MTIME)
        ret.write = statx_timestamp_to_ts(stx.stx_mtime);
    return ret;
#else
    struct stat s;
    if (!do_stat(path.c_str(), &s))
        return std::unexpected(Error::from_errno("could not stat '{}'", path));
    FileTimes ret;
    ret.access = Timestamp(s.st_atim);
    ret.write = Timestamp(s.st_mtim);
    return ret;
#endif
}

Timestamp last_write(ZStringView path)
{
    return times(path).value_or(FileTimes()).write;
}

Result<uint64_t> file_size(ZStringView path)
{
    struct stat s;
    if (!do_stat(path.c_str(), &s))
        return std::unexpected(Error::from_errno("could not stat '{}'", path));
    return s.st_size;
}

std::string tmp_path()
{
    for (const char *var : {"TMPDIR", "TMP", "TEMP"})
    {
        const std::optional<std::string> path = env::get(var);
        if (path.has_value())
            return *path;
    }
    return "/tmp";
}

Result<std::string> make_tmp_directory(const std::string & prefix)
{
    if (prefix.size() + 6 > PATH_MAX)
        return std::unexpected(Error(invalid_argument, "path too long: {}", prefix));

    std::string path;
    path.reserve(prefix.size() + 6 + 1);
    path += prefix;
    path += "XXXXXX";
    if (mkdtemp(path.data()) == nullptr)
    {
        return std::unexpected(Error::from_errno("could not make tmp directory '{}'", prefix));
    }
    return path;
}

Result<void> make_directory(ZStringView path, unsigned int mode)
{
    if (is_dir(path))
        return {};
    if (path.empty())
        return std::unexpected(Error(invalid_argument, "empty path"));
    if (mkdir(path.c_str(), mode) != 0)
    {
        return std::unexpected(Error::from_errno("could not make directory '{}'", path));
    }
    return {};
}

std::vector<std::string> recursive_children(const std::string & path, uint32_t max_depth)
{
    std::vector<std::string> ret;
    uint32_t current_depth = 0;
    get_recursive_children(path, ret, current_depth, max_depth);
    return ret;
}

std::vector<std::string> children(const std::string & path)
{
    std::vector<std::string> ret;
    DIR *dir_ptr;
    struct dirent *dirent;
    if ((dir_ptr = opendir(path.c_str())) != NULL)
    {
        while ((dirent = readdir(dir_ptr)) != NULL)
        {
            if (strcmp(dirent->d_name, ".") == 0 || strcmp(dirent->d_name, "..") == 0)
                continue;
            if (is_dir_entry(combine(path, dirent->d_name), dirent->d_type))
                ret.push_back(std::string(dirent->d_name) + sep_str());
            else
                ret.push_back(dirent->d_name);
        }
        closedir(dir_ptr);
    }
    return ret;
}

Result<void> remove_directories(const std::string & path)
{
    std::string root = path;
    while (root.size() > 1 && root.back() == sep())
        root.pop_back();

    const int fd = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0 && errno == ENOENT)
        return {};
    if (fd < 0)
        return std::unexpected(Error::from_errno("could not open directory '{}'", path));

    Result<void> res = {};
    remove_children(fd, root, res);
    return res;
}

Result<void> truncate(ZStringView path, int64_t size)
{
    if (::truncate(path.c_str(), static_cast<off_t>(size)) != 0)
    {
        return std::unexpected(Error::from_errno("could not truncate '{}' to {} bytes", path, size));
    }
    return {};
}

Result<void> copy_file(const std::string & from,
                       const std::string & to,
                       const std::function<bool(uint64_t, uint64_t)> & progress)
{
    int in_fd = ::open(from.c_str(), O_RDONLY | O_CLOEXEC);
    if (in_fd < 0)
    {
        return std::unexpected(Error::from_errno("could not open '{}' for copy", from));
    }
    struct stat s;
    if (::fstat(in_fd, &s) != 0)
    {
        std::unexpected<Error> ret(Error::from_errno("could not stat '{}'", from));
        ::close(in_fd);
        return ret;
    }
    const uint64_t total = s.st_size > 0 ? static_cast<uint64_t>(s.st_size) : 0;

    // refused before the destination is truncated, as CopyFile2 does
    if (S_ISDIR(s.st_mode))
    {
        ::close(in_fd);
        return std::unexpected(Error(invalid_argument, "could not copy '{}': is a directory", from));
    }

    // opening the destination would truncate the source itself
    struct stat dst;
    const bool has_dst = ::stat(to.c_str(), &dst) == 0;
    if (has_dst && dst.st_dev == s.st_dev && dst.st_ino == s.st_ino)
    {
        ::close(in_fd);
        return std::unexpected(Error(invalid_argument, "'{}' and '{}' are the same file", from, to));
    }
    // realpath follows a link planted in a sticky directory, which the kernel refuses to follow (protected_symlinks)
    if (!has_dst && errno == EACCES)
    {
        std::unexpected<Error> ret(Error::from_errno("could not access '{}'", to));
        ::close(in_fd);
        return ret;
    }

    // copied beside the destination then renamed over it: a failed copy keeps the old one, a link is followed as cp
    const std::string resolved = is_symlink(to) ? realpath(to) : "";
    const std::string target = resolved.empty() ? to : resolved;
    std::string tmp_path = target + ".sihd-XXXXXX";
    int out_fd = ::mkostemp(tmp_path.data(), O_CLOEXEC);
    if (out_fd < 0)
    {
        std::unexpected<Error> ret(Error::from_errno("could not create a temporary copy of '{}'", to));
        ::close(in_fd);
        return ret;
    }

    Result<CopyResult> result = CopyResult::done;
#if defined(__linux__)
    if (total > 0)
    {
        result = kernel_copy(in_fd, out_fd, total, progress);
        if (result && *result == CopyResult::unsupported)
            result = read_write_copy_loop(in_fd, out_fd, total, progress);
    }
    else
#endif
    {
        // unknown size (empty file, procfs, pipes): read/write is the only strategy reaching EOF
        result = read_write_copy_loop(in_fd, out_fd, total, progress);
    }

    if (result && *result == CopyResult::cancelled)
    {
        ::close(in_fd);
        ::close(out_fd);
        ::unlink(tmp_path.c_str());
        return std::unexpected(Error(interrupted, "copy of '{}' to '{}' cancelled", from, to));
    }

    if (!result)
    {
        ::close(in_fd);
        ::close(out_fd);
        ::unlink(tmp_path.c_str());
        SIHD_UNEXPECTED_RETURN_CTX(result, "could not copy '{}' to '{}'", from, to);
    }
    ::close(in_fd);
    Result<void> res {};
    // CopyFile2 preserves the source metadata; mirror it for symmetry, without the setuid and setgid bits as cp
    if (::fchmod(out_fd, s.st_mode & 0777) != 0)
    {
        res = std::unexpected(Error::from_errno("could not preserve permissions of '{}'", to));
    }
#if defined(SIHD_FS_HAS_STATX)
    else
    {
        const struct timespec times[2] = {s.st_atim, s.st_mtim};
        if (::futimens(out_fd, times) != 0)
        {
            res = std::unexpected(Error::from_errno("could not preserve times of '{}'", to));
        }
    }
#endif
    if (::close(out_fd) != 0 && res)
    {
        res = std::unexpected(Error::from_errno("could not close '{}'", to));
    }
    if (res && ::rename(tmp_path.c_str(), target.c_str()) != 0)
    {
        res = std::unexpected(Error::from_errno("could not replace '{}'", to));
    }
    if (!res)
        ::unlink(tmp_path.c_str());
    return res;
}

std::string realpath(ZStringView path)
{
    char *real = ::realpath(path.c_str(), nullptr);
    if (!real)
        return "";
    std::string result(real);
    free(real);
    return result;
}

Result<void> rename(ZStringView from, ZStringView to)
{
    if (::rename(from.c_str(), to.c_str()) != 0)
        return std::unexpected(Error::from_errno("could not rename '{}' to '{}'", from, to));
    return {};
}

Result<void> chdir(ZStringView path)
{
    if (::chdir(path.c_str()) != 0)
    {
        return std::unexpected(Error::from_errno("could not chdir to '{}'", path));
    }
    return {};
}

MountType mount_type([[maybe_unused]] const std::string & path)
{
#if defined(__SIHD_LINUX__) && !defined(__SIHD_EMSCRIPTEN__)
    struct statfs buf;
    if (::statfs(path.c_str(), &buf) != 0)
        return MountType::unknown;

    switch (static_cast<unsigned long>(buf.f_type))
    {
        case NFS_SUPER_MAGIC:
        case SMB_SUPER_MAGIC:
        case 0xFF534D42UL: // CIFS_MAGIC_NUMBER
        case 0xFE534D42UL: // SMB2_MAGIC_NUMBER
        case V9FS_MAGIC:
            return MountType::network;
        case TMPFS_MAGIC:
        case RAMFS_MAGIC:
            return MountType::ram;
        case SQUASHFS_MAGIC:
            return MountType::readonly;
        // pseudo filesystems have no storage backing
        case PROC_SUPER_MAGIC:
        case SYSFS_MAGIC:
        case DEVTMPFS_MAGIC:
        case DEVPTS_SUPER_MAGIC:
        case HUGETLBFS_MAGIC:
        case CGROUP_SUPER_MAGIC:
        case CGROUP2_SUPER_MAGIC:
        case BPF_FS_MAGIC:
        case NSFS_MAGIC:
        case PIPEFS_MAGIC:
        case SOCKFS_MAGIC:
        case MQUEUE_MAGIC:
        case DEBUGFS_MAGIC:
        case TRACEFS_MAGIC:
        case CONFIGFS_MAGIC:
        case SECURITYFS_MAGIC:
        case SELINUX_MAGIC:
        case BINFMTFS_MAGIC:
        case PSTOREFS_MAGIC:
        case FUSE_CTL_SUPER_MAGIC:
        case EFIVARFS_MAGIC:
            return MountType::unknown;
        default:
            // FUSE remotes (sshfs) land here as local: telling them apart needs parsing the mount source
            return MountType::local;
    }
#else
    return MountType::unknown;
#endif
}

StorageMedium storage_medium([[maybe_unused]] const std::string & path)
{
    // no rotational backing for these (or backing is a loop file)
    const MountType type = mount_type(path);
    if (type == MountType::network || type == MountType::ram || type == MountType::readonly)
        return StorageMedium::unknown;

#if defined(__SIHD_LINUX__) && !defined(__SIHD_ANDROID__) && !defined(__SIHD_EMSCRIPTEN__)
    struct stat s;
    if (!do_stat(path, &s))
        return StorageMedium::unknown;
    return storage_medium_from_devnum(s.st_dev);
#else
    return StorageMedium::unknown;
#endif
}

Result<uint64_t> free_space(const std::string & path)
{
    struct statvfs vfs;
    if (::statvfs(path.c_str(), &vfs) != 0)
        return std::unexpected(Error::from_errno("could not statfs '{}'", path));
    return (uint64_t)vfs.f_bavail * vfs.f_frsize;
}

Result<uint64_t> total_space(const std::string & path)
{
    struct statvfs vfs;
    if (::statvfs(path.c_str(), &vfs) != 0)
        return std::unexpected(Error::from_errno("could not statfs '{}'", path));
    return (uint64_t)vfs.f_blocks * vfs.f_frsize;
}

#if defined(__SIHD_LINUX__)

std::vector<MountEntry> mounts()
{
    std::vector<MountEntry> ret;
    FILE *file = setmntent("/proc/mounts", "r");
    if (file == nullptr)
        return ret;
    mntent entry;
    char buf[4096];
    while (getmntent_r(file, &entry, buf, sizeof(buf)) != nullptr)
    {
        ret.push_back({entry.mnt_fsname, entry.mnt_dir, entry.mnt_type, mount_type(entry.mnt_dir)});
    }
    endmntent(file);
    return ret;
}

#else

std::vector<MountEntry> mounts()
{
    return {};
}

#endif

} // namespace sihd::sys::fs
