#include <filesystem>

#include <gtest/gtest.h>
#include <libssh/sftp.h>

#include <sihd/ssh/Sftp.hpp>
#include <sihd/ssh/SshSession.hpp>
#include <sihd/ssh/SshSubsystemSftp.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Stopwatch.hpp>
#include <sihd/util/Waitable.hpp>
#include <sihd/util/ansi.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/time.hpp>

#if !defined(__SIHD_WINDOWS__)
# include <fcntl.h>
# include <sys/stat.h>
# include <unistd.h>
#endif

#include "ssh_test_helpers.hpp"

namespace test
{
SIHD_LOGGER;
using namespace sihd::ssh;
using namespace sihd::util;
using namespace sihd::sys;

constexpr uint32_t full_read_size = 255 * 1024;

class TestSftp: public ::testing::Test
{
    protected:
        TestSftp() { LoggerManager::stream(); }

        virtual ~TestSftp() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}

        void open_jail(std::string_view name)
        {
            const std::string jail = fs::combine(_base.path(), "jail");
            ASSERT_TRUE(fs::make_directories(jail));
            this->open_root(name, jail);
        }

        void open_root(std::string_view name, const std::string & root)
        {
            _jail = root;
            _server = make_test_server_with_sftp(name, _jail);
            ASSERT_NE(_server, nullptr);
            ASSERT_TRUE(connect_to_test_server(*_server, _session));
            _client = std::make_unique<SftpPacketClient>(_session);
            ASSERT_TRUE(_client->open());
        }

        // same as open_jail, the end of the server side handler can be waited for
        void open_watched_server()
        {
            struct WatchedSftp: public SshSubsystemSftp
            {
                    explicit WatchedSftp(TestSftp & test): _test(test) {}
                    ~WatchedSftp() override
                    {
                        auto lock = _test._ended_waitable.guard();
                        _test._ended = true;
                        _test._ended_waitable.notify_all();
                    }

                    bool forward_output() override
                    {
                        const bool ret = SshSubsystemSftp::forward_output();
                        // closed by a reply that ended the session
                        const auto raw_channel = static_cast<ssh_channel>(this->channel()->channel());
                        if (raw_channel != nullptr && ssh_channel_window_size(raw_channel) < full_read_size)
                        {
                            auto lock = _test._ended_waitable.guard();
                            _test._window_full = true;
                            _test._ended_waitable.notify_all();
                        }
                        return ret;
                    }

                    TestSftp & _test;
            };

            _jail = _base.path();
            _server = std::make_unique<SshServerHelper>("test-sftp-watched");
            _server->handler.set_subsystem_handler_callback(
                [this](SshSession *, SshChannel *, std::string_view, bool, const WinSize &) -> ISshSubsystemHandler * {
                    auto *sftp = new WatchedSftp(*this);
                    sftp->set_root_path(_jail);
                    return sftp;
                });
            ASSERT_TRUE(_server->start());
            ASSERT_TRUE(connect_to_test_server(*_server, _session));
            _client = std::make_unique<SftpPacketClient>(_session);
            ASSERT_TRUE(_client->open());
        }

        bool wait_sftp_ended()
        {
            return _ended_waitable.wait_for(Duration(time::sec(5)), [this] { return _ended; });
        }

        // the server cannot send one more whole read
        bool wait_window_full()
        {
            return _ended_waitable.wait_for(Duration(time::sec(5)), [this] { return _window_full; });
        }

        int set_attributes(std::string_view path, uint32_t flags, const std::string & attributes)
        {
            auto reply = _client->request(SSH_FXP_SETSTAT,
                                          SftpPacketClient::str(path) + SftpPacketClient::u32(flags) + attributes);
            return reply.has_value() ? reply->status() : -1;
        }

        int write_at(const std::string & handle, uint64_t offset, std::string_view data)
        {
            auto reply = _client->request(
                SSH_FXP_WRITE,
                SftpPacketClient::str(handle) + SftpPacketClient::u64(offset) + SftpPacketClient::str(data));
            return reply.has_value() ? reply->status() : -1;
        }

        int close_handle(const std::string & handle)
        {
            auto reply = _client->request(SSH_FXP_CLOSE, SftpPacketClient::str(handle));
            return reply.has_value() ? reply->status() : -1;
        }

        std::string client_realpath(std::string_view path)
        {
            constexpr size_t name_count_size = sizeof(uint32_t);
            auto reply = _client->request_path(SSH_FXP_REALPATH, path);
            if (!reply.has_value() || reply->type != SSH_FXP_NAME)
                return "<refused>";
            return reply->string_at(name_count_size);
        }

        TmpDir _base;
        std::string _jail;
        // outlive the server, whose handlers signal them
        Waitable _ended_waitable;
        bool _ended = false;
        bool _window_full = false;
        std::unique_ptr<SshServerHelper> _server;
        SshSession _session;
        std::unique_ptr<SftpPacketClient> _client;
};

TEST_F(TestSftp, test_sftp)
{
    TmpDir tmp_dir;

    std::string test_dir = sihd::sys::fs::combine(tmp_dir.path(), "mkdir");
    SIHD_UNEXPECTED_LOG(sihd::sys::fs::remove_directories(test_dir));
    SIHD_UNEXPECTED_LOG(sihd::sys::fs::make_directories(test_dir));

    // windows has no single root, the absolute test paths start with a drive: no jail
    auto test_server = make_test_server_with_sftp("test-sftp", build::is_windows ? "" : "/");
    ASSERT_NE(test_server, nullptr);

    SshSession session;
    ASSERT_TRUE(connect_to_test_server(*test_server, session));
    EXPECT_TRUE(session.connected());

    Sftp sftp = session.make_sftp();
    ASSERT_TRUE(sftp.open().has_value());
    EXPECT_TRUE(sftp.mkdir(test_dir + "/new_dir").has_value());
    EXPECT_TRUE(fs::is_dir(test_dir + "/new_dir"));

    EXPECT_TRUE(sftp.send_file("test/resources/file.txt", test_dir + "/sent_file.txt").has_value());
    EXPECT_TRUE(sftp.get_file(fs::cwd() + "/test/resources/file.txt", test_dir + "/recv_file.txt").has_value());
    EXPECT_TRUE(fs::is_file(test_dir + "/sent_file.txt"));
    EXPECT_TRUE(fs::is_file(test_dir + "/recv_file.txt"));
    EXPECT_EQ(fs::file_size(test_dir + "/sent_file.txt").value(), fs::file_size("test/resources/file.txt").value());

    auto listed = sftp.list_dir_filenames(test_dir);
    ASSERT_TRUE(listed.has_value());
    const std::vector<std::string> & list = *listed;
    EXPECT_EQ(list.size(), 3u);
    EXPECT_TRUE(std::find(list.begin(), list.end(), "recv_file.txt") != list.end());
    EXPECT_TRUE(std::find(list.begin(), list.end(), "sent_file.txt") != list.end());
    EXPECT_TRUE(std::find(list.begin(), list.end(), "new_dir/") != list.end());
    for (const std::string & name : list)
    {
        SIHD_LOG(debug, "{}", name);
    }

    auto attrs = sftp.list_dir(test_dir);
    ASSERT_TRUE(attrs.has_value());
    EXPECT_EQ(attrs->size(), 3u);

    int nlink = 0;
    int nregular = 0;
    int ndir = 0;

    for (const SftpAttribute & attr : *attrs)
    {
        if (attr.is_file())
        {
            EXPECT_EQ(attr.size(), fs::file_size("test/resources/file.txt").value());
        }
        nlink += (int)attr.is_link();
        nregular += (int)attr.is_file();
        ndir += (int)attr.is_dir();
    }
    EXPECT_EQ(nlink, 0);
    EXPECT_EQ(nregular, 2);
    EXPECT_EQ(ndir, 1);
}

TEST_F(TestSftp, test_sftp_large_file_attribute)
{
    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);

    const std::string large_file = fs::combine(tmp_dir.path(), "large.bin");
    const int64_t large_size = 5LL * 1024 * 1024 * 1024;
    ASSERT_TRUE(fs::write_binary(large_file, "").has_value());
    ASSERT_TRUE(fs::truncate(large_file, large_size).has_value());

    auto test_server = make_test_server_with_sftp("test-sftp-large", build::is_windows ? "" : "/");
    ASSERT_NE(test_server, nullptr);

    SshSession session;
    ASSERT_TRUE(connect_to_test_server(*test_server, session));

    Sftp sftp = session.make_sftp();
    ASSERT_TRUE(sftp.open().has_value());

    auto attrs = sftp.list_dir(tmp_dir.path());
    ASSERT_TRUE(attrs.has_value());
    ASSERT_EQ(attrs->size(), 1u);
    EXPECT_EQ((*attrs)[0].size(), static_cast<uint64_t>(large_size));
}

TEST_F(TestSftp, test_sftp_readlink)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "the sftp server refuses symbolic links on windows";

    TmpDir tmp_dir;
    ASSERT_TRUE(tmp_dir);

    const std::string target = fs::combine(tmp_dir.path(), "target.txt");
    const std::string link = fs::combine(tmp_dir.path(), "link.txt");
    ASSERT_TRUE(fs::write(target, "hello"));
    std::filesystem::create_symlink(target, link);

    auto test_server = make_test_server_with_sftp("test-sftp-readlink", "/");
    ASSERT_NE(test_server, nullptr);

    SshSession session;
    ASSERT_TRUE(connect_to_test_server(*test_server, session));

    Sftp sftp = session.make_sftp();
    ASSERT_TRUE(sftp.open().has_value());

    auto read_target = sftp.readlink(link);
    ASSERT_TRUE(read_target.has_value()) << read_target.error().message;
    EXPECT_EQ(*read_target, target);

    EXPECT_FALSE(sftp.readlink(target).has_value());
}

TEST_F(TestSftp, test_sftp_jail_blocks_traversal)
{
    TmpDir base;
    std::string jail = fs::combine(base.path(), "jail");
    ASSERT_TRUE(fs::make_directories(jail));

    // Secret sits OUTSIDE the jail (in its parent)
    std::string secret = fs::combine(base.path(), "secret.txt");
    ASSERT_TRUE(fs::write(secret, "TOPSECRET"));
    ASSERT_TRUE(fs::write(fs::combine(jail, "ok.txt"), "hello"));

    auto test_server = make_test_server_with_sftp("test-sftp-jail", jail);
    ASSERT_NE(test_server, nullptr);

    SshSession session;
    ASSERT_TRUE(connect_to_test_server(*test_server, session));

    Sftp sftp = session.make_sftp();
    ASSERT_TRUE(sftp.open().has_value());

    TmpDir out;
    std::string leaked = fs::combine(out.path(), "leaked.txt");

    EXPECT_FALSE(sftp.get_file("../secret.txt", leaked).has_value());
    EXPECT_FALSE(fs::is_file(leaked));

    std::string got = fs::combine(out.path(), "got.txt");
    EXPECT_TRUE(sftp.get_file("ok.txt", got).has_value());
    EXPECT_TRUE(fs::is_file(got));

    EXPECT_FALSE(sftp.send_file(fs::combine(jail, "ok.txt"), "../escape.txt").has_value());
    EXPECT_FALSE(fs::is_file(fs::combine(base.path(), "escape.txt")));
}

TEST_F(TestSftp, test_sftp_sessions_in_a_row_on_one_connection)
{
    TmpDir base;
    ASSERT_TRUE(fs::write(fs::combine(base.path(), "ok.txt"), "hello"));
    auto test_server = make_test_server_with_sftp("test-sftp-in-a-row", base.path());
    ASSERT_NE(test_server, nullptr);

    SshSession session;
    ASSERT_TRUE(connect_to_test_server(*test_server, session));

    // the next channel may reuse the address of the sftp channel the server just freed
    for (int i = 0; i < 5; ++i)
    {
        Sftp sftp = session.make_sftp();
        ASSERT_TRUE(sftp.open().has_value()) << "sftp session " << i;
        EXPECT_EQ(sftp.list_dir_filenames("/").value_or(std::vector<std::string> {}),
                  std::vector<std::string> {"ok.txt"})
            << "sftp session " << i;
    }
}

TEST_F(TestSftp, test_sftp_get_missing_file_keeps_local_file)
{
    TmpDir base;
    auto test_server = make_test_server_with_sftp("test-sftp-get-missing", base.path());
    ASSERT_NE(test_server, nullptr);

    SshSession session;
    ASSERT_TRUE(connect_to_test_server(*test_server, session));

    Sftp sftp = session.make_sftp();
    ASSERT_TRUE(sftp.open().has_value());

    TmpDir out;
    const std::string local = fs::combine(out.path(), "keep.txt");
    ASSERT_TRUE(fs::write(local, "precious"));

    EXPECT_FALSE(sftp.get_file("missing.txt", local).has_value());

    EXPECT_EQ(fs::read_all(local).value_or(""), "precious");
}

TEST_F(TestSftp, test_sftp_jail_escaping_link_blocks_writes)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "the sftp server refuses symbolic links on windows";

    TmpDir base;
    const std::string jail = fs::combine(base.path(), "jail");
    const std::string outside = fs::combine(base.path(), "outside");
    ASSERT_TRUE(fs::make_directories(jail));
    ASSERT_TRUE(fs::make_directories(outside));
    ASSERT_TRUE(fs::write(fs::combine(jail, "ok.txt"), "hello"));
    std::filesystem::create_directory_symlink(outside, fs::combine(jail, "out"));

    auto test_server = make_test_server_with_sftp("test-sftp-escaping-link", jail);
    ASSERT_NE(test_server, nullptr);

    SshSession session;
    ASSERT_TRUE(connect_to_test_server(*test_server, session));

    Sftp sftp = session.make_sftp();
    ASSERT_TRUE(sftp.open().has_value());

    EXPECT_FALSE(sftp.mkdir("/out/created").has_value());
    EXPECT_FALSE(sftp.send_file(fs::combine(jail, "ok.txt"), "/out/sent.txt").has_value());

    EXPECT_FALSE(fs::exists(fs::combine(outside, "created")));
    EXPECT_FALSE(fs::exists(fs::combine(outside, "sent.txt")));
}

TEST_F(TestSftp, test_sftp_jail_escape_never_targets_root)
{
    TmpDir base;
    const std::string jail = fs::combine(base.path(), "jail");
    ASSERT_TRUE(fs::make_directories(jail));
    const unsigned int jail_mode = fs::permission_get(jail);

    auto test_server = make_test_server_with_sftp("test-sftp-escape-root", jail);
    ASSERT_NE(test_server, nullptr);

    SshSession session;
    ASSERT_TRUE(connect_to_test_server(*test_server, session));

    Sftp sftp = session.make_sftp();
    ASSERT_TRUE(sftp.open().has_value());

    EXPECT_FALSE(sftp.chmod("/../elsewhere", 0500).has_value());
    EXPECT_FALSE(sftp.rmdir("/../elsewhere").has_value());
    EXPECT_FALSE(sftp.rmdir("/").has_value());

    EXPECT_TRUE(fs::is_dir(jail));
    EXPECT_EQ(fs::permission_get(jail), jail_mode);
}

TEST_F(TestSftp, test_sftp_link_operations_keep_target)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "the sftp server refuses symbolic links on windows";

    TmpDir jail;
    const std::string target = fs::combine(jail.path(), "target.txt");
    ASSERT_TRUE(fs::write(target, "hello"));
    std::filesystem::create_symlink(target, fs::combine(jail.path(), "removed.txt"));
    std::filesystem::create_symlink(target, fs::combine(jail.path(), "renamed.txt"));

    auto test_server = make_test_server_with_sftp("test-sftp-link-ops", jail.path());
    ASSERT_NE(test_server, nullptr);

    SshSession session;
    ASSERT_TRUE(connect_to_test_server(*test_server, session));

    Sftp sftp = session.make_sftp();
    ASSERT_TRUE(sftp.open().has_value());

    EXPECT_TRUE(sftp.rm("/removed.txt").has_value());
    EXPECT_TRUE(sftp.rename("/renamed.txt", "/moved.txt").has_value());

    EXPECT_TRUE(fs::is_file(target));
    EXPECT_FALSE(std::filesystem::is_symlink(std::filesystem::symlink_status(fs::combine(jail.path(), "removed.txt"))));
    EXPECT_TRUE(std::filesystem::is_symlink(fs::combine(jail.path(), "moved.txt")));
}

TEST_F(TestSftp, test_sftp_read_length_capped)
{
    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-read-cap"));
    ASSERT_TRUE(fs::write(fs::combine(_jail, "big.bin"), std::string(1024 * 1024, 'x')));

    const std::string handle = _client->open_file("/big.bin", SSH_FXF_READ);
    ASSERT_FALSE(handle.empty());

    auto reply = _client->request(
        SSH_FXP_READ,
        SftpPacketClient::str(handle) + SftpPacketClient::u64(0) + SftpPacketClient::u32(255 * 1024));
    ASSERT_TRUE(reply.has_value());
    ASSERT_EQ(reply->type, SSH_FXP_DATA);
    EXPECT_EQ(reply->string_at(0).size(), 255u * 1024);

    Stopwatch watch;
    const auto refused = _client->request(
        SSH_FXP_READ,
        SftpPacketClient::str(handle) + SftpPacketClient::u64(0) + SftpPacketClient::u32(1024 * 1024));
    const Duration refusal_time = watch.time();

    // answered with the 255 KiB cap or by closing the channel, never left waiting
    EXPECT_TRUE(!refused.has_value() || refused->string_at(0).size() == 255u * 1024);
    EXPECT_LT(refusal_time, Duration(time::sec(2)));
}

TEST_F(TestSftp, test_sftp_readdir_pages_a_big_directory)
{
    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-readdir-pages"));
    const std::string big_dir = fs::combine(_jail, "big");
    ASSERT_TRUE(fs::make_directories(big_dir));
    constexpr uint32_t file_count = 3000;
    for (uint32_t i = 0; i < file_count; ++i)
        ASSERT_TRUE(fs::write(fs::combine(big_dir, "file_with_a_rather_long_name_" + std::to_string(i)), ""));
    auto opened = _client->request_path(SSH_FXP_OPENDIR, "/big");
    ASSERT_TRUE(opened.has_value());
    ASSERT_EQ(opened->type, SSH_FXP_HANDLE);
    const std::string handle = opened->string_at(0);

    uint32_t listed = 0;
    size_t biggest_reply = 0;
    auto reply = _client->request(SSH_FXP_READDIR, SftpPacketClient::str(handle));
    while (reply.has_value() && reply->type == SSH_FXP_NAME)
    {
        listed += SftpPacketClient::read_u32(reply->body, 0);
        biggest_reply = std::max(biggest_reply, reply->body.size());
        reply = _client->request(SSH_FXP_READDIR, SftpPacketClient::str(handle));
    }

    ASSERT_TRUE(reply.has_value());
    EXPECT_EQ(reply->status(), SSH_FX_EOF);
    EXPECT_EQ(listed, file_count);
    // an OpenSSH client refuses a packet over 256 KiB
    EXPECT_LT(biggest_reply, 256u * 1024);
}

TEST_F(TestSftp, test_sftp_open_flags_keep_data)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "the sftp server needs a jail root";

    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-open-flags"));
    const std::string file = fs::combine(_jail, "data.txt");
    ASSERT_TRUE(fs::write(file, "0123456789"));

    std::string handle = _client->open_file("/data.txt", SSH_FXF_WRITE | SSH_FXF_CREAT);
    ASSERT_FALSE(handle.empty());
    EXPECT_EQ(write_at(handle, 2, "ab"), SSH_FX_OK);
    EXPECT_EQ(close_handle(handle), SSH_FX_OK);
    EXPECT_EQ(fs::read_all(file).value(), "01ab456789");

    auto excl = _client->request(SSH_FXP_OPEN,
                                 SftpPacketClient::str("/data.txt")
                                     + SftpPacketClient::u32(SSH_FXF_WRITE | SSH_FXF_CREAT | SSH_FXF_EXCL)
                                     + SftpPacketClient::u32(0));
    ASSERT_TRUE(excl.has_value());
    EXPECT_EQ(excl->status(), SSH_FX_FILE_ALREADY_EXISTS);
    EXPECT_EQ(fs::read_all(file).value(), "01ab456789");

    handle = _client->open_file("/data.txt", SSH_FXF_READ | SSH_FXF_WRITE | SSH_FXF_CREAT);
    ASSERT_FALSE(handle.empty());
    EXPECT_EQ(write_at(handle, 0, "cd"), SSH_FX_OK);
    EXPECT_EQ(close_handle(handle), SSH_FX_OK);
    EXPECT_EQ(fs::read_all(file).value(), "cdab456789");

    handle = _client->open_file("/data.txt", SSH_FXF_WRITE | SSH_FXF_APPEND);
    ASSERT_FALSE(handle.empty());
    EXPECT_EQ(write_at(handle, 0, "!"), SSH_FX_OK);
    EXPECT_EQ(close_handle(handle), SSH_FX_OK);
    EXPECT_EQ(fs::read_all(file).value(), "cdab456789!");

    handle = _client->open_file("/data.txt", SSH_FXF_WRITE | SSH_FXF_CREAT | SSH_FXF_TRUNC);
    ASSERT_FALSE(handle.empty());
    EXPECT_EQ(write_at(handle, 0, "z"), SSH_FX_OK);
    EXPECT_EQ(close_handle(handle), SSH_FX_OK);
    EXPECT_EQ(fs::read_all(file).value(), "z");
}

TEST_F(TestSftp, test_sftp_fsetstat_targets_handle)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "permission bits are not posix on windows";

    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-fsetstat"));
    const std::string file = fs::combine(_jail, "a.txt");
    ASSERT_TRUE(fs::write(file, "hello"));
    ASSERT_TRUE(fs::permission_set(file, 0644));
    const unsigned int jail_mode = fs::permission_get(_jail);

    const std::string handle = _client->open_file("/a.txt", SSH_FXF_READ | SSH_FXF_WRITE);
    ASSERT_FALSE(handle.empty());
    auto reply = _client->request(SSH_FXP_FSETSTAT,
                                  SftpPacketClient::str(handle) + SftpPacketClient::u32(SSH_FILEXFER_ATTR_PERMISSIONS)
                                      + SftpPacketClient::u32(0600));
    ASSERT_TRUE(reply.has_value());
    EXPECT_EQ(reply->status(), SSH_FX_OK);

    EXPECT_EQ(fs::permission_get(file), 0600u);
    EXPECT_EQ(fs::permission_get(_jail), jail_mode);
}

TEST_F(TestSftp, test_sftp_fsetstat_follows_a_renamed_file)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "permission bits are not posix on windows";

    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-fsetstat-renamed"));
    const std::string opened = fs::combine(_jail, "opened.txt");
    const std::string renamed = fs::combine(_jail, "renamed.txt");
    ASSERT_TRUE(fs::write(opened, "opened"));
    const std::string handle = _client->open_file("/opened.txt", SSH_FXF_READ | SSH_FXF_WRITE);
    ASSERT_FALSE(handle.empty());
    ASSERT_TRUE(fs::rename(opened, renamed));
    ASSERT_TRUE(fs::write(opened, "replacement"));
    ASSERT_TRUE(fs::permission_set(opened, 0644));

    auto reply = _client->request(SSH_FXP_FSETSTAT,
                                  SftpPacketClient::str(handle) + SftpPacketClient::u32(SSH_FILEXFER_ATTR_PERMISSIONS)
                                      + SftpPacketClient::u32(0600));

    ASSERT_TRUE(reply.has_value());
    EXPECT_EQ(reply->status(), SSH_FX_OK);
    EXPECT_EQ(fs::permission_get(renamed), 0600u);
    EXPECT_EQ(fs::permission_get(opened), 0644u);
}

TEST_F(TestSftp, test_sftp_setstat_never_sets_the_setuid_bit)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "permission bits are not posix on windows";

    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-setuid"));
    const std::string file = fs::combine(_jail, "tool");
    ASSERT_TRUE(fs::write(file, "tool"));

    EXPECT_EQ(set_attributes("/tool", SSH_FILEXFER_ATTR_PERMISSIONS, SftpPacketClient::u32(06755)), SSH_FX_OK);

    EXPECT_EQ(fs::permission_get(file), 0755u);
}

TEST_F(TestSftp, test_sftp_setstat_refuses_a_chown_by_default)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "no uid on windows";

    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-chown"));
    const std::string file = fs::combine(_jail, "file.txt");
    ASSERT_TRUE(fs::write(file, "data"));
    uint32_t owner = 0;
    uint32_t group = 0;
#if !defined(__SIHD_WINDOWS__)
    owner = ::getuid();
    group = ::getgid();
#endif

    EXPECT_EQ(set_attributes("/file.txt",
                             SSH_FILEXFER_ATTR_UIDGID,
                             SftpPacketClient::u32(owner) + SftpPacketClient::u32(group)),
              SSH_FX_PERMISSION_DENIED);
}

#if !defined(__SIHD_WINDOWS__)
TEST_F(TestSftp, test_sftp_setstat_changes_the_owner_when_allowed)
{
    const std::string root = fs::combine(_base.path(), "jail");
    ASSERT_TRUE(fs::make_directories(root));
    ASSERT_TRUE(fs::write(fs::combine(root, "file.txt"), "data"));
    SshServerHelper server("test-sftp-chown-allowed");
    server.enable_sftp(root, true);
    ASSERT_TRUE(server.start());
    SshSession session;
    ASSERT_TRUE(connect_to_test_server(server, session));
    _client = std::make_unique<SftpPacketClient>(session);
    ASSERT_TRUE(_client->open());

    EXPECT_EQ(set_attributes("/file.txt",
                             SSH_FILEXFER_ATTR_UIDGID,
                             SftpPacketClient::u32(::getuid()) + SftpPacketClient::u32(::getgid())),
              SSH_FX_OK);
    _client.reset();
}
#endif

TEST_F(TestSftp, test_sftp_setstat_applies_the_times)
{
    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-times"));
    const std::string file = fs::combine(_jail, "file.txt");
    ASSERT_TRUE(fs::write(file, "data"));
    constexpr uint32_t access_time = 1'000'000'000;
    constexpr uint32_t modification_time = 1'100'000'000;

    EXPECT_EQ(set_attributes("/file.txt",
                             SSH_FILEXFER_ATTR_ACMODTIME,
                             SftpPacketClient::u32(access_time) + SftpPacketClient::u32(modification_time)),
              SSH_FX_OK);

    EXPECT_EQ(fs::last_write(file).seconds(), modification_time);
}

TEST_F(TestSftp, test_sftp_relative_root_is_jailed)
{
    if constexpr (build::is_windows)
        GTEST_SKIP() << "looks for a posix path";

    ASSERT_NO_FATAL_FAILURE(open_root("test-sftp-relative-root", "."));

    auto reply = _client->request_path(SSH_FXP_STAT, "/etc/passwd");

    ASSERT_TRUE(reply.has_value());
    EXPECT_EQ(reply->status(), SSH_FX_NO_SUCH_FILE);
    EXPECT_FALSE(_client->open_file("/test/TestSftp.cpp", SSH_FXF_READ).empty());
}

TEST_F(TestSftp, test_sftp_errors_never_name_the_host_path)
{
    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-error-text"));
    constexpr size_t message_offset = sizeof(uint32_t);

    for (const uint8_t request_type : {SSH_FXP_STAT, SSH_FXP_LSTAT, SSH_FXP_OPENDIR, SSH_FXP_REMOVE, SSH_FXP_RMDIR})
    {
        auto reply = _client->request_path(request_type, "/missing");

        ASSERT_TRUE(reply.has_value());
        EXPECT_EQ(reply->status(), SSH_FX_NO_SUCH_FILE);
        EXPECT_EQ(reply->string_at(message_offset).find(_jail), std::string::npos) << int(request_type);
    }
}

TEST_F(TestSftp, test_sftp_write_on_a_full_device_is_reported)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "/dev/full is linux only";

    ASSERT_NO_FATAL_FAILURE(open_root("test-sftp-full-device", "/dev"));
    const std::string handle = _client->open_file("/full", SSH_FXF_WRITE);
    ASSERT_FALSE(handle.empty());

    const int write_status = write_at(handle, 0, "data");
    const int close_status = close_handle(handle);

    EXPECT_TRUE(write_status == SSH_FX_FAILURE || close_status == SSH_FX_FAILURE)
        << "write " << write_status << ", close " << close_status;
}

TEST_F(TestSftp, test_sftp_transfers_report_a_full_device)
{
    if constexpr (!build::is_linux)
        GTEST_SKIP() << "/dev/full is linux only";

    const std::string source = fs::combine(_base.path(), "source.txt");
    ASSERT_TRUE(fs::write(source, "data"));
    ASSERT_NO_FATAL_FAILURE(open_root("test-sftp-transfer-full-device", "/"));
    Sftp sftp = _session.make_sftp();
    ASSERT_TRUE(sftp.open().has_value());

    EXPECT_FALSE(sftp.get_file(source, "/dev/full").has_value());
    EXPECT_FALSE(sftp.send_file(source, "/dev/full").has_value());
}

TEST_F(TestSftp, test_sftp_replies_stay_whole_when_the_client_is_slow)
{
    constexpr uint32_t reads_count = 16;
    constexpr uint32_t read_size = full_read_size;
    ASSERT_NO_FATAL_FAILURE(this->open_watched_server());
    ASSERT_TRUE(fs::write(fs::combine(_jail, "big.bin"), std::string(reads_count * read_size, 'x')));
    const std::string handle = _client->open_file("/big.bin", SSH_FXF_READ);
    ASSERT_FALSE(handle.empty());

    for (uint32_t read_idx = 0; read_idx < reads_count; ++read_idx)
    {
        ASSERT_TRUE(_client->send_request(SSH_FXP_READ,
                                          SftpPacketClient::str(handle) + SftpPacketClient::u64(read_idx * read_size)
                                              + SftpPacketClient::u32(read_size)));
    }
    ASSERT_TRUE(this->wait_window_full());

    for (uint32_t read_idx = 0; read_idx < reads_count; ++read_idx)
    {
        const auto reply = _client->receive_reply();
        ASSERT_TRUE(reply.has_value()) << read_idx;
        ASSERT_EQ(reply->type, SSH_FXP_DATA) << read_idx;
        ASSERT_EQ(reply->string_at(0).size(), read_size) << read_idx;
    }
}

TEST_F(TestSftp, test_sftp_handles_are_capped)
{
    constexpr size_t default_max_handles = 256;
    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-handle-cap"));
    ASSERT_TRUE(fs::write(fs::combine(_jail, "file.txt"), "data"));

    size_t opened = 0;
    while (opened <= default_max_handles && !_client->open_file("/file.txt", SSH_FXF_READ).empty())
        ++opened;

    EXPECT_EQ(opened, default_max_handles);
}

TEST_F(TestSftp, test_sftp_open_refuses_a_fifo)
{
#if defined(__SIHD_WINDOWS__)
    GTEST_SKIP() << "no fifo on windows";
#else
    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-fifo"));
    const std::string fifo = fs::combine(_jail, "fifo");
    ASSERT_EQ(::mkfifo(fifo.c_str(), 0600), 0);

    auto reply = _client->request(
        SSH_FXP_OPEN,
        SftpPacketClient::str("/fifo") + SftpPacketClient::u32(SSH_FXF_READ) + SftpPacketClient::u32(0));

    EXPECT_TRUE(reply.has_value());
    EXPECT_EQ(reply.has_value() ? reply->status() : -1, SSH_FX_FAILURE);
    // a server blocked in open() is released by a writer
    const int writer = ::open(fifo.c_str(), O_RDWR | O_NONBLOCK);
    ::close(writer);
#endif
}

TEST_F(TestSftp, test_sftp_refuses_calls_before_open)
{
    auto test_server = make_test_server("test-sftp-not-open");
    ASSERT_NE(test_server, nullptr);
    SshSession session;
    ASSERT_TRUE(connect_to_test_server(*test_server, session));
    Sftp sftp = session.make_sftp();

    const auto made = sftp.mkdir("/dir");

    ASSERT_FALSE(made.has_value());
    EXPECT_EQ(made.error().code, ErrorCode::not_initialized);
    EXPECT_FALSE(sftp.list_dir("/").has_value());
    EXPECT_FALSE(sftp.get_file("/file", "file").has_value());
    EXPECT_EQ(sftp.version(), -1);
    EXPECT_TRUE(sftp.extensions().empty());
}

TEST_F(TestSftp, test_sftp_realpath_stays_in_jail)
{
    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-realpath"));
    ASSERT_TRUE(fs::make_directories(fs::combine(_jail, "sub")));

    EXPECT_EQ(client_realpath("."), "/");
    EXPECT_EQ(client_realpath("/"), "/");
    EXPECT_EQ(client_realpath("/sub/.."), "/");
    EXPECT_EQ(client_realpath("sub"), "/sub");
    EXPECT_EQ(client_realpath("/sub/./"), "/sub");
}

TEST_F(TestSftp, test_sftp_lstat_jail_root)
{
    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-lstat-root"));

    auto root = _client->request_path(SSH_FXP_LSTAT, "/");
    ASSERT_TRUE(root.has_value());
    EXPECT_EQ(root->type, SSH_FXP_ATTRS);

    auto dot = _client->request_path(SSH_FXP_LSTAT, ".");
    ASSERT_TRUE(dot.has_value());
    EXPECT_EQ(dot->type, SSH_FXP_ATTRS);
}

TEST_F(TestSftp, test_sftp_partial_packet_leaves_the_server_serving)
{
    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-partial-packet"));
    // a request length announced, its bytes never sent
    ASSERT_TRUE(_client->send_raw(SftpPacketClient::u32(64)));

    SshSession other;
    Stopwatch watch;
    const bool connected = connect_to_test_server(*_server, other);
    const Duration connect_time = watch.time();

    EXPECT_TRUE(connected);
    EXPECT_LT(connect_time, Duration(time::sec(2)));
}

TEST_F(TestSftp, test_sftp_announces_no_extension)
{
    ASSERT_NO_FATAL_FAILURE(open_jail("test-sftp-extensions"));

    // openssh renames with posix-rename when it is announced, the server only knows the standard rename
    EXPECT_EQ(_client->extensions(), "");
}

TEST_F(TestSftp, test_sftp_ends_with_a_channel_closed_on_a_partial_packet)
{
    ASSERT_NO_FATAL_FAILURE(this->open_watched_server());
    ASSERT_TRUE(_client->send_raw(std::string(3, '\0')));

    _client.reset();

    EXPECT_TRUE(this->wait_sftp_ended());
}

TEST_F(TestSftp, test_sftp_ends_with_a_channel_closed_before_its_replies)
{
    constexpr uint32_t reads_count = 32;
    constexpr uint32_t read_size = full_read_size;
    ASSERT_NO_FATAL_FAILURE(this->open_watched_server());
    ASSERT_TRUE(fs::write(fs::combine(_jail, "big.bin"), std::string(read_size, 'x')));
    const std::string handle = _client->open_file("/big.bin", SSH_FXF_READ);
    ASSERT_FALSE(handle.empty());
    // more than the window of the client holds: replies wait
    for (uint32_t read_idx = 0; read_idx < reads_count; ++read_idx)
    {
        ASSERT_TRUE(_client->send_request(
            SSH_FXP_READ,
            SftpPacketClient::str(handle) + SftpPacketClient::u64(0) + SftpPacketClient::u32(read_size)));
    }
    ASSERT_TRUE(this->wait_window_full());

    _client.reset();

    EXPECT_TRUE(this->wait_sftp_ended());
}
} // namespace test
