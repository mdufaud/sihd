/**
 * @file SshSubsystemSftp.cpp
 * @brief SFTP subsystem handler implementation using libssh's SFTP server API.
 */

#include <sys/stat.h>

#include <sihd/sys/platform.hpp>

#include "sihd/ssh/utils.hpp"

#if !defined(__SIHD_WINDOWS__)
# include <fcntl.h>
# include <unistd.h>
#else
# include <io.h>
# include <sys/utime.h>
#endif

#include <algorithm>
#include <array>
#include <cstring>

// Define WITH_SERVER before including sftp.h to get sftp_server_* functions
#define WITH_SERVER 1

#include <map>

#include <libssh/callbacks.h>
#include <libssh/libssh.h>
#include <libssh/server.h>
#include <libssh/sftp.h>

#include <sihd/ssh/SshChannel.hpp>
#include <sihd/ssh/SshSession.hpp>
#include <sihd/ssh/SshSubsystemSftp.hpp>
#include <sihd/sys/File.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/endian.hpp>
#include <sihd/util/str.hpp>
#include <sihd/util/time.hpp>

#if defined(__SIHD_WINDOWS__)
# ifndef PATH_MAX
#  define PATH_MAX MAX_PATH
# endif
# ifndef S_ISLNK
#  define S_ISLNK(m) (0)
# endif
#endif

using enum sihd::util::ErrorCode;
using namespace sihd::util;

namespace sihd::ssh
{

using namespace sihd::sys;

SIHD_LOGGER;

namespace
{

constexpr size_t packet_length_size = sizeof(uint32_t);

// sftp packets are a big endian length then that many bytes
size_t complete_packets(const uint8_t *data, size_t len)
{
    size_t count = 0;
    size_t offset = 0;
    while (data != nullptr && len - offset >= packet_length_size)
    {
        const uint32_t size = endian::read_be<uint32_t>(data + offset, packet_length_size);
        if (len - offset - packet_length_size < size)
            break;
        offset += packet_length_size + size;
        ++count;
    }
    return count;
}

// a READ asks for any length: answer at most what OpenSSH's sftp-server does, short reads are legal
constexpr uint32_t max_read_length = 256 * 1024 - 1024;
// a whole directory in one NAME packet outgrows the 256 KiB an OpenSSH client accepts
constexpr size_t max_readdir_entries = 100;
// type, id, lengths and attributes around the names or the data of a reply
constexpr size_t reply_overhead = 128;
// the setuid, setgid and sticky bits stay with the owner of the server
constexpr uint32_t client_mode_mask = 0777;

constexpr std::array<std::pair<mode_t, char>, 9> permission_bits {{
    {S_IRUSR, 'r'},
    {S_IWUSR, 'w'},
    {S_IXUSR, 'x'},
    {S_IRGRP, 'r'},
    {S_IWGRP, 'w'},
    {S_IXGRP, 'x'},
    {S_IROTH, 'r'},
    {S_IWOTH, 'w'},
    {S_IXOTH, 'x'},
}};

#if defined(__SIHD_WINDOWS__)

// struct stat has a 32-bit st_size on windows
using FileStat = struct _stat64;

int stat_file(const std::string & path, FileStat & st, bool)
{
    return ::_stat64(path.c_str(), &st);
}

#else

using FileStat = struct stat;

int stat_file(const std::string & path, FileStat & st, bool follow_links)
{
    return follow_links ? ::stat(path.c_str(), &st) : ::lstat(path.c_str(), &st);
}

#endif

// by descriptor when there is one: a renamed file is still the one the client opened
struct AttributesTarget
{
        std::string path;
        int fd = -1;
};

int set_mode(const AttributesTarget & target, uint32_t mode)
{
#if !defined(__SIHD_WINDOWS__)
    if (target.fd >= 0)
        return ::fchmod(target.fd, mode);
#endif
    return ::chmod(target.path.c_str(), static_cast<mode_t>(mode));
}

int set_owner([[maybe_unused]] const AttributesTarget & target,
              [[maybe_unused]] uint32_t uid,
              [[maybe_unused]] uint32_t gid)
{
#if !defined(__SIHD_WINDOWS__)
    return target.fd >= 0 ? ::fchown(target.fd, uid, gid) : ::chown(target.path.c_str(), uid, gid);
#else
    return 0;
#endif
}

int set_times(const AttributesTarget & target, uint32_t access_time, uint32_t modification_time)
{
#if !defined(__SIHD_WINDOWS__)
    const struct timespec times[2] = {{static_cast<time_t>(access_time), 0},
                                      {static_cast<time_t>(modification_time), 0}};
    return target.fd >= 0 ? ::futimens(target.fd, times) : ::utimensat(AT_FDCWD, target.path.c_str(), times, 0);
#else
    struct __utimbuf64 times = {access_time, modification_time};
    return target.fd >= 0 ? ::_futime64(target.fd, &times) : ::_utime64(target.path.c_str(), &times);
#endif
}

Result<void> set_size(const AttributesTarget & target, uint64_t size)
{
#if !defined(__SIHD_WINDOWS__)
    if (target.fd >= 0)
    {
        if (::ftruncate(target.fd, static_cast<off_t>(size)) == 0)
            return {};
        return std::unexpected(Error::from_errno("could not truncate '{}'", target.path));
    }
#endif
    return fs::truncate(target.path, static_cast<int64_t>(size));
}

SshSubsystemSftp::SftpAttributes attributes_from_stat(const std::string & name, const FileStat & st)
{
    SshSubsystemSftp::SftpAttributes attrs;
    attrs.name = name;
    // Keep full mode including file type bits (S_IFDIR, S_IFREG, etc.)
    // SFTP v3 derives file type from the mode field, not a separate type field
    attrs.permissions = st.st_mode;
    attrs.uid = st.st_uid;
    attrs.gid = st.st_gid;
    attrs.size = st.st_size;
    attrs.atime = st.st_atime;
    attrs.mtime = st.st_mtime;

    if (S_ISDIR(st.st_mode))
        attrs.type = SSH_FILEXFER_TYPE_DIRECTORY;
    else if (S_ISLNK(st.st_mode))
        attrs.type = SSH_FILEXFER_TYPE_SYMLINK;
    else if (S_ISREG(st.st_mode))
        attrs.type = SSH_FILEXFER_TYPE_REGULAR;
    else
        attrs.type = SSH_FILEXFER_TYPE_SPECIAL;

    std::string mode_str(1, S_ISDIR(st.st_mode) ? 'd' : (S_ISLNK(st.st_mode) ? 'l' : '-'));
    for (const auto & [bit, letter] : permission_bits)
        mode_str += (st.st_mode & bit) ? letter : '-';

    std::array<char, 64> time_str;
    struct tm tm_info = time::to_tm(st.st_mtime * static_cast<int64_t>(1e9), true);
    strftime(time_str.data(), time_str.size(), "%b %d %H:%M", &tm_info);

    attrs.longname = fmt::format("{} {:3d} {:5d} {:5d} {:8d} {} {}",
                                 mode_str,
                                 static_cast<int>(st.st_nlink),
                                 st.st_uid,
                                 st.st_gid,
                                 attrs.size,
                                 time_str.data(),
                                 name);

    return attrs;
}

} // namespace

// a file, or the listing of a directory
struct OpenHandle
{
        std::string path;
        File file;
        std::vector<std::string> children;
        size_t position = 0;

        bool is_file() const { return file.is_open(); }
};

struct ClientMessageFree
{
        void operator()(sftp_client_message_struct *message) const { sftp_client_message_free(message); }
};

struct SshSubsystemSftp::Impl
{
        SshChannel *channel = nullptr;
        sftp_session_struct *sftp = nullptr;
        bool running = false;
        bool initialized = false;
        bool closed = false;
        std::string root_path;
        bool allow_chown = false;
        size_t max_open_handles = SshSubsystemSftp::default_max_open_handles;
        uint64_t next_handle_id = 1;
        std::map<std::string, OpenHandle> handles;
        // its reply is larger than the window the client left
        std::unique_ptr<sftp_client_message_struct, ClientMessageFree> waiting_message;
        size_t largest_window = 0;
        // sftp_get_client_message spins until a whole packet arrived: only complete ones are read
        size_t ready_packets = 0;
        // ssh_channel_is_eof stays false while the start of a cut packet is unread
        bool peer_finished = false;
        // no more room for a reply can come
        bool peer_closed = false;
        ssh_channel_callbacks_struct channel_callbacks {};

        static void on_peer_eof(ssh_session, ssh_channel, void *userdata)
        {
            static_cast<Impl *>(userdata)->peer_finished = true;
        }

        static void on_peer_close(ssh_session, ssh_channel, void *userdata)
        {
            static_cast<Impl *>(userdata)->peer_finished = true;
            static_cast<Impl *>(userdata)->peer_closed = true;
        }

        bool do_init();
        void handle_message(sftp_client_message_struct *msg);
        void handle_realpath(sftp_client_message_struct *msg);
        void handle_stat(sftp_client_message_struct *msg, bool follow_links);
        void handle_opendir(sftp_client_message_struct *msg);
        void handle_readdir(sftp_client_message_struct *msg);
        void handle_close(sftp_client_message_struct *msg);

        void handle_mkdir(sftp_client_message_struct *msg);
        void handle_rmdir(sftp_client_message_struct *msg);
        void handle_open(sftp_client_message_struct *msg);
        void handle_read(sftp_client_message_struct *msg);
        void handle_write(sftp_client_message_struct *msg);

        void handle_remove(sftp_client_message_struct *msg);
        void handle_rename(sftp_client_message_struct *msg);
        void handle_extended(sftp_client_message_struct *msg);
        void handle_setstat(sftp_client_message_struct *msg);
        void handle_readlink(sftp_client_message_struct *msg);
        void handle_symlink(sftp_client_message_struct *msg);

        // bytes a reply can take: half of the largest window seen, a client opens it again by halves
        size_t max_reply_size() const;
        size_t reply_size(sftp_client_message_struct *msg) const;
        bool has_room_for_reply(sftp_client_message_struct *msg);

        OpenHandle *find_handle(sftp_client_message_struct *msg);
        void reply_new_handle(sftp_client_message_struct *msg, OpenHandle && opened);

        Result<std::string> resolve_path(const std::string & path);
        Result<std::string> resolve_entry_path(const std::string & path);
        bool reply_if_refused(sftp_client_message_struct *msg, const Result<std::string> & resolved);
        std::string generate_handle();
        void reply_status(sftp_client_message_struct *msg, uint32_t status, const std::string & message = "");
        // the client gets the status alone: the message names paths of the host
        void reply_error(sftp_client_message_struct *msg, const Error & error);
};

SshSubsystemSftp::StatResult SshSubsystemSftp::StatResult::ok(const SftpAttributes & attrs)
{
    return {true, SSH_FX_OK, attrs};
}

SshSubsystemSftp::StatResult SshSubsystemSftp::StatResult::error(uint32_t code)
{
    return {false, code, {}};
}

SshSubsystemSftp::ReaddirResult SshSubsystemSftp::ReaddirResult::ok(std::vector<SftpAttributes> entries, bool eof)
{
    return {true, eof, SSH_FX_OK, std::move(entries)};
}

SshSubsystemSftp::ReaddirResult SshSubsystemSftp::ReaddirResult::end()
{
    return {true, true, SSH_FX_EOF, {}};
}

SshSubsystemSftp::ReaddirResult SshSubsystemSftp::ReaddirResult::error(uint32_t code)
{
    return {false, false, code, {}};
}

SshSubsystemSftp::ReadResult SshSubsystemSftp::ReadResult::ok(std::vector<char> data)
{
    return {true, false, SSH_FX_OK, std::move(data)};
}

SshSubsystemSftp::ReadResult SshSubsystemSftp::ReadResult::end()
{
    return {true, true, SSH_FX_EOF, {}};
}

SshSubsystemSftp::ReadResult SshSubsystemSftp::ReadResult::error(uint32_t code)
{
    return {false, false, code, {}};
}

SshSubsystemSftp::OpResult SshSubsystemSftp::OpResult::ok()
{
    return {true, SSH_FX_OK, ""};
}

SshSubsystemSftp::OpResult SshSubsystemSftp::OpResult::error(uint32_t code, const std::string & msg)
{
    return {false, code, msg};
}

namespace
{

sftp_attributes create_sftp_attributes(const SshSubsystemSftp::SftpAttributes & attrs)
{
    sftp_attributes sa = static_cast<sftp_attributes>(calloc(1, sizeof(struct sftp_attributes_struct)));
    if (!sa)
        return nullptr;

    sa->name = strdup(attrs.name.c_str());
    sa->longname = strdup(attrs.longname.c_str());
    sa->permissions = static_cast<uint32_t>(attrs.permissions);
    sa->uid = static_cast<uint32_t>(attrs.uid);
    sa->gid = static_cast<uint32_t>(attrs.gid);
    sa->size = attrs.size;
    sa->atime = attrs.atime;
    sa->mtime = attrs.mtime;
    sa->type = attrs.type;
    sa->flags = SSH_FILEXFER_ATTR_SIZE | SSH_FILEXFER_ATTR_PERMISSIONS | SSH_FILEXFER_ATTR_UIDGID
                | SSH_FILEXFER_ATTR_ACMODTIME;

    return sa;
}

uint32_t sftp_status_from_error(const Error & err)
{
    switch (err.code)
    {
        case invalid_argument:
        case overflow:
            return SSH_FX_BAD_MESSAGE;
        case not_found:
            return SSH_FX_NO_SUCH_FILE;
        case permission_denied:
            return SSH_FX_PERMISSION_DENIED;
        case not_supported:
            return SSH_FX_OP_UNSUPPORTED;
        case already_exists:
            return SSH_FX_FILE_ALREADY_EXISTS;
        case closed:
            return SSH_FX_NO_CONNECTION;
        default:
            return SSH_FX_FAILURE;
    }
}

} // namespace

SshSubsystemSftp::SshSubsystemSftp(): _impl_ptr(new Impl())
{
    SIHD_UNEXPECTED_LOG(utils::init());
}

SshSubsystemSftp::~SshSubsystemSftp()
{
    // Close if the poll loop never did (e.g. server stopped before channel EOF)
    if (!_impl_ptr->closed)
        on_close();
    SIHD_UNEXPECTED_LOG(utils::finalize());
}

SshChannel *SshSubsystemSftp::channel() const
{
    return _impl_ptr->channel;
}

bool SshSubsystemSftp::is_running() const
{
    return _impl_ptr->running;
}

bool SshSubsystemSftp::forward_output()
{
    if (!_impl_ptr->running || !_impl_ptr->sftp)
        return false;
    const bool ready = _impl_ptr->waiting_message != nullptr || _impl_ptr->ready_packets > 0;
    while (_impl_ptr->waiting_message != nullptr || _impl_ptr->ready_packets > 0)
    {
        if (_impl_ptr->waiting_message != nullptr)
        {
            if (!_impl_ptr->has_room_for_reply(_impl_ptr->waiting_message.get()))
            {
                if (_impl_ptr->peer_closed)
                    this->on_eof();
                return false;
            }
            _impl_ptr->handle_message(_impl_ptr->waiting_message.get());
            _impl_ptr->waiting_message.reset();
            continue;
        }
        // a reply can show the data callback the buffer again: it recounts what is left
        --_impl_ptr->ready_packets;
        if (!_impl_ptr->initialized)
        {
            if (!_impl_ptr->do_init())
                return false;
            continue;
        }
        sftp_client_message msg = sftp_get_client_message(_impl_ptr->sftp);
        if (msg == nullptr)
        {
            // libssh dropped the request with its id: closing is the only answer the client can get
            SIHD_LOG(warning, "SshSubsystemSftp: refused request: {}", ssh_get_error(_impl_ptr->sftp->session));
            _impl_ptr->running = false;
            return false;
        }
        _impl_ptr->waiting_message.reset(msg);
    }
    if (_impl_ptr->peer_finished)
        this->on_eof();
    return ready;
}

size_t SshSubsystemSftp::Impl::max_reply_size() const
{
    return largest_window / 2;
}

size_t SshSubsystemSftp::Impl::reply_size(sftp_client_message_struct *msg) const
{
    size_t size = reply_overhead;
    switch (sftp_client_message_get_type(msg))
    {
        case SSH_FXP_READ:
            size += std::min(msg->len, max_read_length);
            break;
        case SSH_FXP_READDIR:
        case SSH_FXP_REALPATH:
        case SSH_FXP_READLINK:
            // the name twice, as a path then as a line of ls
            size += 2 * PATH_MAX;
            break;
        default:
            break;
    }
    return std::min(size, this->max_reply_size());
}

// the session never blocks: libssh cuts a reply at the end of the window and drops the rest
bool SshSubsystemSftp::Impl::has_room_for_reply(sftp_client_message_struct *msg)
{
    const size_t window = ssh_channel_window_size(static_cast<ssh_channel>(channel->channel()));
    largest_window = std::max(largest_window, window);
    return window >= this->reply_size(msg);
}

void SshSubsystemSftp::set_root_path(std::string_view path)
{
    _impl_ptr->root_path = path;
    if (!_impl_ptr->root_path.empty() && _impl_ptr->root_path.back() != '/')
        _impl_ptr->root_path += '/';
}

void SshSubsystemSftp::set_allow_chown(bool active)
{
    _impl_ptr->allow_chown = active;
}

void SshSubsystemSftp::set_max_open_handles(size_t count)
{
    _impl_ptr->max_open_handles = count;
}

bool SshSubsystemSftp::on_start(SshChannel *channel, bool has_pty, [[maybe_unused]] const WinSize & winsize)
{
    _impl_ptr->channel = channel;

    if (has_pty)
    {
        SIHD_LOG(warning, "SshSubsystemSftp: SFTP does not use PTY");
    }

    ssh_channel ssh_chan = static_cast<ssh_channel>(channel->channel());
    if (!ssh_chan)
    {
        SIHD_LOG(error, "SshSubsystemSftp: invalid channel");
        return false;
    }

    ssh_session ssh_sess = ssh_channel_get_session(ssh_chan);
    if (!ssh_sess)
    {
        SIHD_LOG(error, "SshSubsystemSftp: cannot get SSH session from channel");
        return false;
    }

    _impl_ptr->sftp = sftp_server_new(ssh_sess, ssh_chan);
    if (!_impl_ptr->sftp)
    {
        SIHD_LOG(error, "SshSubsystemSftp: failed to create SFTP session");
        return false;
    }

    _impl_ptr->channel_callbacks.userdata = _impl_ptr.get();
    _impl_ptr->channel_callbacks.channel_eof_function = Impl::on_peer_eof;
    _impl_ptr->channel_callbacks.channel_close_function = Impl::on_peer_close;
    ssh_callbacks_init(&_impl_ptr->channel_callbacks);
    if (ssh_add_channel_callbacks(ssh_chan, &_impl_ptr->channel_callbacks) != SSH_OK)
    {
        SIHD_LOG(error, "SshSubsystemSftp: cannot watch the end of the channel");
        return false;
    }

    // the SSH_FXP_INIT of the client is not here yet: do_init() reads it

    _impl_ptr->running = true;
    _impl_ptr->initialized = false;

    SIHD_LOG(debug, "SshSubsystemSftp: started (waiting for SFTP init)");
    return true;
}

bool SshSubsystemSftp::Impl::do_init()
{
    if (initialized)
        return true;

    if (!sftp)
        return false;

    // not sftp_server_init: it leaks the message and announces extensions handle_message does not know
    const std::unique_ptr<sftp_client_message_struct, ClientMessageFree> init(sftp_get_client_message(sftp));
    if (init == nullptr || sftp_client_message_get_type(init.get()) != SSH_FXP_INIT)
    {
        SIHD_LOG(error, "SshSubsystemSftp: the client did not start with SSH_FXP_INIT");
        running = false;
        return false;
    }

    sftp->version = std::min(sftp->client_version, LIBSFTP_VERSION);
    std::array<uint8_t, packet_length_size + 1 + sizeof(uint32_t)> reply;
    endian::write_be<uint32_t>(reply.size() - packet_length_size, reply.data(), packet_length_size);
    reply[packet_length_size] = SSH_FXP_VERSION;
    endian::write_be<uint32_t>(sftp->version, reply.data() + packet_length_size + 1, sizeof(uint32_t));
    if (ssh_channel_write(sftp->channel, reply.data(), reply.size()) != static_cast<int>(reply.size()))
    {
        SIHD_LOG(error, "SshSubsystemSftp: could not send the version: {}", ssh_get_error(sftp->session));
        running = false;
        return false;
    }

    initialized = true;
    SIHD_LOG(debug, "SshSubsystemSftp: SFTP initialized successfully");
    return true;
}

int SshSubsystemSftp::on_data(const void *data, size_t len)
{
    if (!_impl_ptr->running || !_impl_ptr->sftp)
        return -1;
    // the bytes stay in libssh for sftp_get_client_message: they are shown whole from its read position
    _impl_ptr->ready_packets = complete_packets(static_cast<const uint8_t *>(data), len);
    return 0;
}

void SshSubsystemSftp::Impl::handle_message(sftp_client_message_struct *msg)
{
    int type = sftp_client_message_get_type(msg);
    SIHD_LOG(debug, "SshSubsystemSftp: received message type {}", type);

    switch (type)
    {
        case SSH_FXP_REALPATH:
            this->handle_realpath(msg);
            break;
        case SSH_FXP_STAT:
            this->handle_stat(msg, true);
            break;
        case SSH_FXP_LSTAT:
            this->handle_stat(msg, false);
            break;
        case SSH_FXP_OPENDIR:
            this->handle_opendir(msg);
            break;
        case SSH_FXP_READDIR:
            this->handle_readdir(msg);
            break;
        case SSH_FXP_CLOSE:
            this->handle_close(msg);
            break;
        case SSH_FXP_MKDIR:
            this->handle_mkdir(msg);
            break;
        case SSH_FXP_RMDIR:
            this->handle_rmdir(msg);
            break;
        case SSH_FXP_OPEN:
            this->handle_open(msg);
            break;
        case SSH_FXP_READ:
            this->handle_read(msg);
            break;
        case SSH_FXP_WRITE:
            this->handle_write(msg);
            break;
        case SSH_FXP_REMOVE:
            this->handle_remove(msg);
            break;
        case SSH_FXP_RENAME:
            this->handle_rename(msg);
            break;
        case SSH_FXP_SETSTAT:
        case SSH_FXP_FSETSTAT:
            this->handle_setstat(msg);
            break;
        case SSH_FXP_READLINK:
            this->handle_readlink(msg);
            break;
        case SSH_FXP_SYMLINK:
            this->handle_symlink(msg);
            break;
        case SSH_FXP_EXTENDED:
            this->handle_extended(msg);
            break;
        default:
            SIHD_LOG(warning, "SshSubsystemSftp: unsupported message type {}", type);
            this->reply_status(msg, SSH_FX_OP_UNSUPPORTED, "Operation not supported");
            break;
    }
}

void SshSubsystemSftp::on_resize([[maybe_unused]] const WinSize & winsize) {}

void SshSubsystemSftp::on_eof()
{
    SIHD_LOG(debug, "SshSubsystemSftp: EOF");
    _impl_ptr->running = false;
}

int SshSubsystemSftp::on_close()
{
    if (_impl_ptr->closed)
        return 0;
    _impl_ptr->closed = true;
    _impl_ptr->running = false;

    SIHD_LOG(debug, "SshSubsystemSftp: closing");

    _impl_ptr->waiting_message.reset();
    _impl_ptr->handles.clear();

    // Close the SSH channel ourselves since we manage channel I/O
    // Note: Do this BEFORE sftp_free() since sftp_free may invalidate the channel
    if (_impl_ptr->channel && _impl_ptr->channel->is_open())
    {
        SIHD_UNEXPECTED_LOG(_impl_ptr->channel->send_eof());
        SIHD_UNEXPECTED_LOG(_impl_ptr->channel->close());
    }

    if (_impl_ptr->sftp)
    {
        ssh_remove_channel_callbacks(_impl_ptr->sftp->channel, &_impl_ptr->channel_callbacks);
        sftp_free(_impl_ptr->sftp);
        _impl_ptr->sftp = nullptr;
        // sftp_free freed the libssh channel: a next channel may get its address
        if (_impl_ptr->channel)
            _impl_ptr->channel->detach();
    }
    return 0;
}

void SshSubsystemSftp::Impl::handle_realpath(sftp_client_message_struct *msg)
{
    const char *filename = sftp_client_message_get_filename(msg);
    std::string path = filename ? filename : "/";

    SIHD_LOG(debug, "SshSubsystemSftp: REALPATH '{}'", str::escape_control(path));

    std::string resolved;
    if (path.empty() || path == ".")
    {
        resolved = "/";
    }
    else
    {
        const auto full = resolve_path(path);
        if (reply_if_refused(msg, full))
            return;
        std::string real_result = sihd::sys::fs::realpath(*full);
        if (real_result.empty() || root_path.empty())
        {
            resolved = real_result.empty() ? path : real_result;
        }
        else
        {
            // answer in the client view where the jail root is "/": host paths never leave the server
            const std::string root = resolve_path("").value_or(root_path);
            const std::string sep = sihd::sys::fs::sep_str();
            if (real_result == root)
                resolved = "/";
            else if (root == sep)
                resolved = real_result;
            else if (real_result.starts_with(root + sep))
            {
                resolved = real_result.substr(root.size());
                std::replace(resolved.begin(), resolved.end(), sihd::sys::fs::sep(), '/');
            }
            else
            {
                reply_status(msg, SSH_FX_PERMISSION_DENIED);
                return;
            }
        }
    }

    if (resolved.empty())
    {
        reply_status(msg, SSH_FX_NO_SUCH_FILE);
        return;
    }

    sftp_attributes attrs = create_sftp_attributes({resolved, resolved, 0, 0, 0, 0, 0, 0, SSH_FILEXFER_TYPE_REGULAR});
    if (attrs)
    {
        sftp_reply_name(msg, resolved.c_str(), attrs);
        sftp_attributes_free(attrs);
    }
    else
    {
        reply_status(msg, SSH_FX_FAILURE);
    }
}

void SshSubsystemSftp::Impl::handle_stat(sftp_client_message_struct *msg, bool follow_links)
{
    const char *filename = sftp_client_message_get_filename(msg);
    std::string path = filename ? filename : "";

    SIHD_LOG(debug, "SshSubsystemSftp: {} '{}'", follow_links ? "STAT" : "LSTAT", str::escape_control(path));

    // windows has no links and the jail root no last component: nothing to keep unfollowed
    const bool names_root = sihd::sys::fs::normalize("/" + path) == "/";
    const bool follow = follow_links || names_root || build::is_windows;
    const auto resolved = follow ? resolve_path(path) : resolve_entry_path(path);
    if (reply_if_refused(msg, resolved))
        return;
    FileStat st;
    const int rc = stat_file(*resolved, st, follow_links);

    if (rc < 0)
    {
        reply_error(msg, Error::from_errno("could not stat '{}'", *resolved));
        return;
    }

    SftpAttributes attrs = attributes_from_stat(sihd::sys::fs::filename(path), st);
    sftp_attributes sa = create_sftp_attributes(attrs);
    if (sa)
    {
        sftp_reply_attr(msg, sa);
        sftp_attributes_free(sa);
    }
    else
    {
        reply_status(msg, SSH_FX_FAILURE);
    }
}

void SshSubsystemSftp::Impl::handle_opendir(sftp_client_message_struct *msg)
{
    const char *filename = sftp_client_message_get_filename(msg);
    std::string path = filename ? filename : "";

    SIHD_LOG(debug, "SshSubsystemSftp: OPENDIR '{}'", str::escape_control(path));

    const auto resolved = resolve_path(path);
    if (reply_if_refused(msg, resolved))
        return;
    if (!sihd::sys::fs::is_dir(*resolved))
    {
        reply_status(msg, SSH_FX_NO_SUCH_FILE, "Not a directory");
        return;
    }
    this->reply_new_handle(msg, {.path = path, .file = {}, .children = fs::children(*resolved)});
}

void SshSubsystemSftp::Impl::handle_readdir(sftp_client_message_struct *msg)
{
    OpenHandle *opened = this->find_handle(msg);
    if (opened == nullptr)
    {
        reply_status(msg, SSH_FX_INVALID_HANDLE);
        return;
    }

    const std::string & path = opened->path;
    SIHD_LOG(debug, "SshSubsystemSftp: READDIR '{}'", str::escape_control(path));

    const auto resolved = resolve_path(path);
    if (reply_if_refused(msg, resolved))
        return;
    if (!sihd::sys::fs::is_dir(*resolved))
    {
        reply_status(msg, SSH_FX_NO_SUCH_FILE);
        return;
    }

    const size_t max_size = std::min<size_t>(this->max_reply_size(),
                                             ssh_channel_window_size(static_cast<ssh_channel>(channel->channel())));
    size_t size = reply_overhead;
    std::vector<SftpAttributes> entries;
    while (entries.size() < max_readdir_entries && opened->position < opened->children.size())
    {
        std::string name = opened->children[opened->position];
        // children ends a directory with a separator
        if (name.ends_with(sihd::sys::fs::sep()))
            name.pop_back();
        FileStat st;
        if (stat_file(sihd::sys::fs::combine(*resolved, name), st, false) == 0)
        {
            SftpAttributes attributes = attributes_from_stat(name, st);
            const size_t entry_size = reply_overhead + attributes.name.size() + attributes.longname.size();
            // the next page starts with the entry this one has no room for
            if (!entries.empty() && size + entry_size > max_size)
                break;
            size += entry_size;
            entries.push_back(std::move(attributes));
        }
        ++opened->position;
    }

    if (entries.empty())
    {
        reply_status(msg, SSH_FX_EOF);
        return;
    }

    for (const auto & entry : entries)
    {
        sftp_attributes attrs = create_sftp_attributes(entry);
        if (attrs)
        {
            sftp_reply_names_add(msg, entry.name.c_str(), entry.longname.c_str(), attrs);
            sftp_attributes_free(attrs);
        }
    }

    sftp_reply_names(msg);
}

void SshSubsystemSftp::Impl::handle_close(sftp_client_message_struct *msg)
{
    const std::string handle = msg->handle != nullptr ? ssh_string_get_char(msg->handle) : "";
    SIHD_LOG(debug, "SshSubsystemSftp: CLOSE handle={}", handle);

    auto closing = handles.extract(handle);
    if (closing.empty())
    {
        reply_status(msg, SSH_FX_INVALID_HANDLE);
        return;
    }
    if (auto closed = closing.mapped().file.close(); !closed)
    {
        reply_error(msg, closed.error());
        return;
    }
    reply_status(msg, SSH_FX_OK);
}

void SshSubsystemSftp::Impl::handle_mkdir(sftp_client_message_struct *msg)
{
    const char *filename = sftp_client_message_get_filename(msg);
    std::string path = filename ? filename : "";
    sftp_attributes attrs = msg->attr;
    uint32_t mode = (attrs && (attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS)) ? attrs->permissions & client_mode_mask
                                                                              : 0755;

    SIHD_LOG(debug, "SshSubsystemSftp: MKDIR '{}' mode={:o}", str::escape_control(path), mode);

    const auto resolved = resolve_path(path);
    if (reply_if_refused(msg, resolved))
        return;
    auto res = sihd::sys::fs::make_directory(*resolved, mode);
    if (!res)
    {
        reply_error(msg, res.error());
        return;
    }

    reply_status(msg, SSH_FX_OK);
}

void SshSubsystemSftp::Impl::handle_rmdir(sftp_client_message_struct *msg)
{
    const char *filename = sftp_client_message_get_filename(msg);
    std::string path = filename ? filename : "";

    SIHD_LOG(debug, "SshSubsystemSftp: RMDIR '{}'", str::escape_control(path));

    const auto resolved = resolve_entry_path(path);
    if (reply_if_refused(msg, resolved))
        return;
    auto res = sihd::sys::fs::remove_directory(*resolved);
    if (!res)
    {
        reply_error(msg, res.error());
        return;
    }

    reply_status(msg, SSH_FX_OK);
}

void SshSubsystemSftp::Impl::handle_open(sftp_client_message_struct *msg)
{
    const char *filename = sftp_client_message_get_filename(msg);
    std::string path = filename ? filename : "";
    uint32_t flags = sftp_client_message_get_flags(msg);
    sftp_attributes attrs = msg->attr;
    uint32_t mode = (attrs && (attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS)) ? attrs->permissions & client_mode_mask
                                                                              : 0644;

    SIHD_LOG(debug, "SshSubsystemSftp: OPEN '{}' flags={:#x} mode={:o}", str::escape_control(path), flags, mode);

    bool has_read = (flags & SSH_FXF_READ) != 0;
    bool has_write = (flags & SSH_FXF_WRITE) != 0;
    bool has_append = (flags & SSH_FXF_APPEND) != 0;
    bool has_trunc = (flags & SSH_FXF_TRUNC) != 0;
    bool has_creat = (flags & SSH_FXF_CREAT) != 0;
    bool has_excl = (flags & SSH_FXF_EXCL) != 0;

    const auto resolved = resolve_path(path);
    if (reply_if_refused(msg, resolved))
        return;
    // the open of a fifo waits for its other end and would stop the whole server
    FileStat st;
    if (stat_file(*resolved, st, true) == 0 && S_ISFIFO(st.st_mode))
    {
        reply_status(msg, SSH_FX_FAILURE, "Not a regular file");
        return;
    }

    // a request with neither access flag reads, as open(2) O_RDONLY did
    sihd::sys::File file;
    auto opened = file.open(*resolved,
                            {.read = has_read || !has_write,
                             .write = has_write,
                             .create = has_creat,
                             .truncate = has_trunc,
                             .exclusive = has_excl,
                             .append = has_append,
                             .permissions = mode});
    if (!opened)
    {
        reply_error(msg, opened.error());
        return;
    }

    // Apply permissions only when creating a new file
    if (has_creat && (attrs && (attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS)))
        SIHD_UNEXPECTED_LOG(sihd::sys::fs::permission_set(*resolved, mode));

    this->reply_new_handle(msg, {.path = path, .file = std::move(file), .children = {}});
}

void SshSubsystemSftp::Impl::handle_read(sftp_client_message_struct *msg)
{
    OpenHandle *opened = this->find_handle(msg);
    if (opened == nullptr || !opened->is_file())
    {
        reply_status(msg, SSH_FX_INVALID_HANDLE);
        return;
    }

    const uint64_t offset = msg->offset;
    const auto len = static_cast<uint32_t>(this->reply_size(msg) - reply_overhead);
    File & file = opened->file;
    const std::string & path = opened->path;

    SIHD_LOG(debug, "SshSubsystemSftp: READ '{}' offset={} len={}", str::escape_control(path), offset, len);

    if (SIHD_UNEXPECTED_LOG(file.seek_begin(static_cast<int64_t>(offset))))
    {
        reply_status(msg, SSH_FX_FAILURE);
        return;
    }

    std::vector<char> buf(len);
    auto read = file.read(buf.data(), len);
    if (SIHD_UNEXPECTED_LOG(read))
    {
        reply_status(msg, SSH_FX_FAILURE);
        return;
    }
    if (*read == 0)
    {
        reply_status(msg, SSH_FX_EOF);
        return;
    }

    sftp_reply_data(msg, buf.data(), static_cast<int>(*read));
}

void SshSubsystemSftp::Impl::handle_write(sftp_client_message_struct *msg)
{
    OpenHandle *opened = this->find_handle(msg);
    if (opened == nullptr || !opened->is_file())
    {
        reply_status(msg, SSH_FX_INVALID_HANDLE);
        return;
    }

    // For WRITE messages, data and length are in msg->data (ssh_string), not msg->len
    // msg->len is only used for READ requests
    if (!msg->data)
    {
        reply_status(msg, SSH_FX_BAD_MESSAGE, "No data in write request");
        return;
    }

    uint64_t offset = msg->offset;
    const char *data = ssh_string_get_char(msg->data);
    uint32_t len = ssh_string_len(msg->data);
    File & file = opened->file;
    const std::string & path = opened->path;

    SIHD_LOG(debug, "SshSubsystemSftp: WRITE '{}' offset={} len={}", str::escape_control(path), offset, len);

    if (SIHD_UNEXPECTED_LOG(file.seek_begin(static_cast<int64_t>(offset))))
    {
        reply_status(msg, SSH_FX_FAILURE);
        return;
    }

    auto wrote = file.write(data, len);
    if (SIHD_UNEXPECTED_LOG(wrote) || *wrote != len)
    {
        if (wrote)
            SIHD_LOG(error, "SshSubsystemSftp: WRITE '{}' short write: {}/{}", str::escape_control(path), *wrote, len);
        reply_status(msg, SSH_FX_FAILURE);
        return;
    }
    // the reply promises the data reached the system, and another handle can read it
    if (auto flushed = file.flush(); !flushed)
    {
        reply_error(msg, flushed.error());
        return;
    }

    reply_status(msg, SSH_FX_OK);
}

void SshSubsystemSftp::Impl::handle_remove(sftp_client_message_struct *msg)
{
    const char *filename = sftp_client_message_get_filename(msg);
    std::string path = filename ? filename : "";

    SIHD_LOG(debug, "SshSubsystemSftp: REMOVE '{}'", str::escape_control(path));

    const auto resolved = resolve_entry_path(path);
    if (reply_if_refused(msg, resolved))
        return;
    auto res = sihd::sys::fs::remove_file(*resolved);
    if (!res)
    {
        reply_error(msg, res.error());
        return;
    }

    reply_status(msg, SSH_FX_OK);
}

void SshSubsystemSftp::Impl::handle_rename(sftp_client_message_struct *msg)
{
    const char *filename = sftp_client_message_get_filename(msg);
    const char *data = sftp_client_message_get_data(msg);
    std::string from = filename ? filename : "";
    std::string to = data ? data : "";

    SIHD_LOG(debug, "SshSubsystemSftp: RENAME '{}' -> '{}'", str::escape_control(from), str::escape_control(to));

    const auto resolved_from = resolve_entry_path(from);
    if (reply_if_refused(msg, resolved_from))
        return;
    const auto resolved_to = resolve_entry_path(to);
    if (reply_if_refused(msg, resolved_to))
        return;
    auto res = sihd::sys::fs::rename(*resolved_from, *resolved_to);
    if (!res)
    {
        reply_error(msg, res.error());
        return;
    }

    reply_status(msg, SSH_FX_OK);
}

void SshSubsystemSftp::Impl::handle_extended(sftp_client_message_struct *msg)
{
    const char *submessage = sftp_client_message_get_submessage(msg);
    const std::string_view name = submessage != nullptr ? submessage : "";

    // announced by libssh to every client: they prefer it to SSH_FXP_RENAME
    if (name == "posix-rename@openssh.com")
    {
        this->handle_rename(msg);
        return;
    }
    SIHD_LOG(warning, "SshSubsystemSftp: unsupported extension '{}'", str::escape_control(name));
    this->reply_status(msg, SSH_FX_OP_UNSUPPORTED, "Operation not supported");
}

void SshSubsystemSftp::Impl::handle_setstat(sftp_client_message_struct *msg)
{
    std::string path;
    AttributesTarget target;
    if (sftp_client_message_get_type(msg) == SSH_FXP_FSETSTAT)
    {
        // a handle, not a filename: an empty path would resolve to the jail root
        OpenHandle *opened = this->find_handle(msg);
        if (opened == nullptr)
        {
            reply_status(msg, SSH_FX_INVALID_HANDLE);
            return;
        }
        path = opened->path;
        if (opened->is_file())
            target.fd = opened->file.fd();
    }
    else
    {
        const char *filename = sftp_client_message_get_filename(msg);
        path = filename ? filename : "";
    }
    sftp_attributes attrs = msg->attr;

    SIHD_LOG(debug, "SshSubsystemSftp: SETSTAT '{}'", str::escape_control(path));

    if (!attrs)
    {
        reply_status(msg, SSH_FX_BAD_MESSAGE);
        return;
    }

    const auto resolved = resolve_path(path);
    if (reply_if_refused(msg, resolved))
        return;
    target.path = *resolved;

    // refused before any other change
    if ((attrs->flags & SSH_FILEXFER_ATTR_UIDGID) && !allow_chown)
    {
        reply_status(msg, SSH_FX_PERMISSION_DENIED);
        return;
    }

    if (attrs->flags & SSH_FILEXFER_ATTR_SIZE)
    {
        if (auto res = set_size(target, attrs->size); !res)
        {
            reply_error(msg, res.error());
            return;
        }
    }

    const bool failed = ((attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS)
                         && set_mode(target, attrs->permissions & client_mode_mask) != 0)
                        || ((attrs->flags & SSH_FILEXFER_ATTR_UIDGID) && set_owner(target, attrs->uid, attrs->gid) != 0)
                        || ((attrs->flags & SSH_FILEXFER_ATTR_ACMODTIME)
                            && set_times(target, attrs->atime, attrs->mtime) != 0);
    if (failed)
    {
        reply_error(msg, Error::from_errno("could not set the attributes of '{}'", target.path));
        return;
    }

    reply_status(msg, SSH_FX_OK);
}

void SshSubsystemSftp::Impl::handle_readlink(sftp_client_message_struct *msg)
{
    const char *filename = sftp_client_message_get_filename(msg);
    std::string path = filename ? filename : "";

    SIHD_LOG(debug, "SshSubsystemSftp: READLINK '{}'", str::escape_control(path));

#if defined(__SIHD_WINDOWS__)
    (void)path;
    reply_status(msg, SSH_FX_OP_UNSUPPORTED, "Symlinks not supported on Windows");
#else
    const auto resolved = resolve_entry_path(path);
    if (reply_if_refused(msg, resolved))
        return;
    std::array<char, PATH_MAX> buf;
    ssize_t len = ::readlink(resolved->c_str(), buf.data(), buf.size() - 1);
    if (len <= 0)
    {
        reply_status(msg, SSH_FX_NO_SUCH_FILE);
        return;
    }

    std::string target(buf.data(), static_cast<size_t>(len));

    sftp_attributes attrs = create_sftp_attributes({target, target, 0, 0, 0, 0, 0, 0, SSH_FILEXFER_TYPE_SYMLINK});
    if (attrs)
    {
        sftp_reply_name(msg, target.c_str(), attrs);
        sftp_attributes_free(attrs);
    }
    else
    {
        reply_status(msg, SSH_FX_FAILURE);
    }
#endif
}

void SshSubsystemSftp::Impl::handle_symlink(sftp_client_message_struct *msg)
{
    const char *filename = sftp_client_message_get_filename(msg);
    const char *data = sftp_client_message_get_data(msg);
    std::string target = filename ? filename : "";
    std::string link = data ? data : "";

    SIHD_LOG(debug, "SshSubsystemSftp: SYMLINK '{}' -> '{}'", str::escape_control(link), str::escape_control(target));

#if defined(__SIHD_WINDOWS__)
    (void)target;
    (void)link;
    reply_status(msg, SSH_FX_OP_UNSUPPORTED, "Symlinks not supported on Windows");
#else
    const auto resolved_link = resolve_entry_path(link);
    if (reply_if_refused(msg, resolved_link))
        return;
    if (::symlink(target.c_str(), resolved_link->c_str()) < 0)
    {
        uint32_t error = (errno == EEXIST) ? SSH_FX_FILE_ALREADY_EXISTS : SSH_FX_PERMISSION_DENIED;
        reply_status(msg, error);
        return;
    }

    reply_status(msg, SSH_FX_OK);
#endif
}

Result<std::string> SshSubsystemSftp::Impl::resolve_path(const std::string & path)
{
    return sihd::sys::fs::jail(root_path, path);
}

// the entry itself, its last component not followed (rm, rename, lstat... act on a link, not its target)
Result<std::string> SshSubsystemSftp::Impl::resolve_entry_path(const std::string & path)
{
    if (root_path.empty())
        return this->resolve_path(path);

    const std::string clean = sihd::sys::fs::normalize("/" + path);
    const std::string name = sihd::sys::fs::filename(clean);
    Result<std::string> entry;
    // windows refuses symbolic links: no last component to keep unfollowed
    if (build::is_windows || name.empty() || name == "..")
        entry = this->resolve_path(path);
    else
    {
        auto parent = this->resolve_path(sihd::sys::fs::parent(clean));
        SIHD_UNEXPECTED_RETURN(parent);
        entry = sihd::sys::fs::combine(*parent, name);
    }
    SIHD_UNEXPECTED_RETURN(entry);

    const auto root = this->resolve_path("");
    if (root && *entry == *root)
        return std::unexpected(Error(permission_denied, "'{}' names the jail root", path));
    return entry;
}

bool SshSubsystemSftp::Impl::reply_if_refused(sftp_client_message_struct *msg, const Result<std::string> & resolved)
{
    if (resolved)
        return false;
    reply_error(msg, resolved.error());
    return true;
}

OpenHandle *SshSubsystemSftp::Impl::find_handle(sftp_client_message_struct *msg)
{
    if (msg->handle == nullptr)
        return nullptr;
    auto it = handles.find(ssh_string_get_char(msg->handle));
    return it != handles.end() ? &it->second : nullptr;
}

void SshSubsystemSftp::Impl::reply_new_handle(sftp_client_message_struct *msg, OpenHandle && opened)
{
    if (max_open_handles > 0 && handles.size() >= max_open_handles)
    {
        reply_status(msg, SSH_FX_FAILURE, "Too many open handles");
        return;
    }

    const std::string handle = generate_handle();
    ssh_string handle_str = ssh_string_from_char(handle.c_str());
    if (handle_str == nullptr)
    {
        reply_status(msg, SSH_FX_FAILURE);
        return;
    }
    handles.emplace(handle, std::move(opened));
    sftp_reply_handle(msg, handle_str);
    ssh_string_free(handle_str);
}

std::string SshSubsystemSftp::Impl::generate_handle()
{
    return fmt::format("sftp_handle_{}", next_handle_id++);
}

void SshSubsystemSftp::Impl::reply_status(sftp_client_message_struct *msg, uint32_t status, const std::string & message)
{
    const char *msg_str = message.empty() ? nullptr : message.c_str();
    sftp_reply_status(msg, status, msg_str);
}

void SshSubsystemSftp::Impl::reply_error(sftp_client_message_struct *msg, const Error & error)
{
    SIHD_LOG(debug, "SshSubsystemSftp: {}", str::escape_control(error.message));
    reply_status(msg, sftp_status_from_error(error));
}

int SshSubsystemSftp::stdout_fd() const
{
    return -1;
}

int SshSubsystemSftp::stderr_fd() const
{
    return -1;
}

bool SshSubsystemSftp::manages_channel_io() const
{
    return true;
}

} // namespace sihd::ssh
