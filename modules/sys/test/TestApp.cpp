#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <sihd/sys/App.hpp>
#include <sihd/sys/TmpDir.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/sys/signal.hpp>
#include <sihd/sys/user.hpp>
#include <sihd/util/AService.hpp>
#include <sihd/util/CliApp.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Duration.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/LoggerAsync.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/str.hpp>
#include <sihd/util/time.hpp>

namespace test
{
SIHD_LOGGER;
using namespace sihd::util;
namespace fs = sihd::sys::fs;
namespace signal = sihd::sys::signal;
namespace os = sihd::sys::os;

namespace
{

struct ConfigApp: sihd::sys::App
{
        using App::App;
        using App::apply_sihd_conf;
        using App::on_conf_reloaded;
};

int run_app(sihd::sys::App & app, const std::vector<std::string> & args)
{
    std::vector<char *> argv;
    argv.push_back(const_cast<char *>("prog"));
    for (const std::string & arg : args)
        argv.push_back(const_cast<char *>(arg.c_str()));
    return app.run((int)argv.size(), argv.data());
}

} // namespace

class TestService: public AService
{
    public:
        bool is_running() const override { return _running; }

    protected:
        bool do_start() override
        {
            started = true;
            _running = true;
            return true;
        }

        bool do_stop() override
        {
            stopped = true;
            _running = false;
            return true;
        }

    public:
        bool started = false;
        bool stopped = false;

    private:
        bool _running = false;
};

class TestApp: public ::testing::Test
{
    protected:
        TestApp() { LoggerManager::stream(); }

        virtual ~TestApp() { LoggerManager::clear_loggers(); }

        virtual void SetUp() { signal::reset_all_received(); }

        virtual void TearDown() {}

        // forward slashes: the path is embedded in JSON confs, where a Windows backslash is an escape
        std::string tmp_path(std::string_view suffix) const
        {
            std::string path = fs::combine(_tmp_dir.path(), suffix);
            std::ranges::replace(path, '\\', '/');
            return path;
        }

    private:
        sihd::sys::TmpDir _tmp_dir;
};

class LogCheckApp: public sihd::sys::App
{
    public:
        using App::App;

        using CliApp::logger;
        using CliApp::sinks;
};

std::string log_through_file_sink(const std::string & log_path,
                                  const std::string & conf_path,
                                  const std::string & sink_keys,
                                  const std::function<void(LogCheckApp &)> & on_emit)
{
    (void)fs::remove_file(log_path);
    EXPECT_TRUE(fs::write(conf_path,
                          R"({"sihd": {"logging": {"sinks": [{"logger": "LoggerFile", "name": "app_log", )" + sink_keys
                              + R"("path": ")" + log_path + R"(", "source_regex": "^dropped::.*$"}]}}})")
                    .has_value());

    // the file logger flushes on destruction
    {
        LogCheckApp app({.name = "sinks", .default_logger = false});
        app.root().add_command("emit", "emit").on_run([&] {
            if (on_emit)
                on_emit(app);
            LoggerManager::log(LogInfo("kept::src", LogLevel::info), "KEPTMSG");
            LoggerManager::log(LogInfo("dropped::src", LogLevel::info), "DROPPEDMSG");
        });
        EXPECT_EQ(run_app(app, {"--conf", conf_path, "emit"}), 0);
    }

    std::string content = fs::read_all(log_path).value_or("");
    (void)fs::remove_file(log_path);
    (void)fs::remove_file(conf_path);
    return content;
}

TEST_F(TestApp, test_conf_file)
{
    std::string path = tmp_path("conf.json");
    ASSERT_TRUE(fs::write(path, R"({"serve": {"host": "confhost", "port": 1234}})").has_value());

    struct
    {
            std::string host = "localhost";
            int port = 80;
    } opts;
    sihd::sys::App app({.name = "conf", .setup_logging = false});
    std::string result;
    Command & serve = app.root().add_command("serve", "serve");
    serve.bind("host", opts.host, "");
    serve.bind("port", opts.port, "");
    serve.on_run([&] { result = fmt::format("{}:{}", opts.host, opts.port); });

    ASSERT_EQ(run_app(app, {"--conf", path, "serve"}), 0);
    EXPECT_EQ(result, "confhost:1234");
    (void)fs::remove_file(path);
}

TEST_F(TestApp, test_conf_file_missing)
{
    sihd::sys::App app({.name = "missing", .setup_logging = false});
    bool ran = false;
    app.root().add_command("run", "run").on_run([&] { ran = true; });

    ASSERT_EQ(run_app(app, {"--conf", "/nonexistent/sihd/conf.json", "run"}), EXIT_FAILURE);
    EXPECT_EQ(app.state(), CliApp::State::error);
    EXPECT_FALSE(ran);
}

TEST_F(TestApp, test_signal_out_of_range)
{
    ConfigApp app({.name = "invalid-signal", .setup_logging = false});
    auto conf = sihd::json::Json::parse(R"({"signals":{"ignore":[0]}})");
    ASSERT_TRUE(conf);
    EXPECT_FALSE(app.apply_sihd_conf(*conf));
}

TEST_F(TestApp, test_log_sinks_file_conf)
{
    if constexpr (build::is_statically_linked && !SIHD_FACTORY_TABLE)
        GTEST_SKIP() << "no factory resolution in this build";

    const std::string content = log_through_file_sink(tmp_path("sinks.log"), tmp_path("sinks.json"), "", {});

    EXPECT_NE(content.find("KEPTMSG"), std::string::npos);
    EXPECT_EQ(content.find("DROPPEDMSG"), std::string::npos);
}

TEST_F(TestApp, test_log_sinks_async_file_conf)
{
    if constexpr (build::is_statically_linked && !SIHD_FACTORY_TABLE)
        GTEST_SKIP() << "no factory resolution in this build";
    bool wrapped = false;

    const std::string content = log_through_file_sink(
        tmp_path("async_sinks.log"),
        tmp_path("async_sinks.json"),
        R"("async": true, "pattern": "{level} {source} {msg}\n", )",
        [&](LogCheckApp & app) { wrapped = dynamic_cast<LoggerAsync *>(app.sinks().get_child("app_log")) != nullptr; });

    EXPECT_TRUE(wrapped);
    EXPECT_EQ(content, "INFO kept::src KEPTMSG\n");
}

#if defined(SIGHUP) && defined(SIGUSR1) && defined(SIGPIPE)
TEST_F(TestApp, test_golden_conf)
{
    if constexpr (build::is_statically_linked)
        GTEST_SKIP() << "the daemon user/group conf resolves through NSS, unavailable in static binaries";

    // its log path is rewritten so concurrent test runs never share the file
    std::string conf = fs::read_all("test/resources/golden_app_conf.json").value_or("");
    ASSERT_FALSE(conf.empty());
    const std::string log_path = tmp_path("golden.log");
    const std::string conf_path = tmp_path("golden.json");
    conf = str::replace(conf, "/tmp/sihd_app.log", log_path);
    ASSERT_TRUE(fs::write(conf_path, conf).has_value());
    (void)fs::remove_file(log_path);

    struct
    {
            std::string host = "localhost";
            int port = 80;
    } opts;

    int reloads = 0;
    int signaled = 0;
    {
        sihd::sys::App app({.name = "golden", .setup_logging = true});
        app.on_reload([&](void) { reloads++; });
        app.on_signal([&](int sig) {
            if (sig == SIGUSR1)
                signaled++;
        });
        Command & serve = app.root().add_command("serve", "serve");

        serve.bind("host", opts.host, "");
        serve.bind("port", opts.port, "");
        serve.on_run([&] {
            (void)signal::kill(os::pid(), SIGUSR1);
            (void)signal::kill(os::pid(), SIGPIPE);
            (void)signal::kill(os::pid(), SIGHUP);
            Duration waited(0);
            while ((signaled == 0 || reloads == 0) && waited < Duration(time::sec(2)))
            {
                app.wait_for_termination(Duration(time::milli(50)));
                waited += Duration(time::milli(50));
            }
            SIHD_LOG(info, "GOLDENMSG");
            if (signaled == 0 || reloads == 0 || app.should_stop())
                app.exit(EXIT_FAILURE);
        });

        ASSERT_EQ(run_app(app, {"--conf", conf_path, "serve"}), 0);
        EXPECT_EQ(opts.host, "0.0.0.0");
        EXPECT_EQ(opts.port, 8080);
        EXPECT_EQ(app.daemon().working_dir(), "/tmp");
    }
    EXPECT_EQ(reloads, 1);
    EXPECT_EQ(signaled, 1);
    auto content = fs::read_all(log_path);
    ASSERT_TRUE(content.has_value());
    EXPECT_NE(content->find("GOLDENMSG"), std::string::npos);
    (void)fs::remove_file(log_path);
    (void)fs::remove_file(conf_path);
}
#endif

#if defined(SIGUSR1)
TEST_F(TestApp, test_signal_unknown_conf)
{
    std::string path = tmp_path("badsig.json");
    ASSERT_TRUE(fs::write(path, R"({"sihd": {"signals": {"ignore": ["NOPE"]}}})").has_value());

    sihd::sys::App app({.name = "badsig", .setup_logging = false});
    bool ran = false;
    app.root().add_command("run", "run").on_run([&] { ran = true; });

    ASSERT_EQ(run_app(app, {"--conf", path, "run"}), EXIT_FAILURE);
    EXPECT_FALSE(ran);
    (void)fs::remove_file(path);
}
#endif

TEST_F(TestApp, test_signal_stop)
{
    // windows kill terminates the process without running handlers
    if constexpr (build::is_windows)
        GTEST_SKIP() << "not supported on windows";

    sihd::sys::App app({.name = "stop", .setup_logging = false});
    app.root().add_command("run", "run").on_run([&] {
        (void)signal::kill(os::pid(), SIGINT);
        app.wait_for_termination(Duration(time::milli(2000)));
        if (app.should_stop() == false)
            app.exit(EXIT_FAILURE);
    });

    ASSERT_EQ(run_app(app, {"run"}), 0);
    EXPECT_TRUE(app.should_stop());
    EXPECT_EQ(app.state(), CliApp::State::stopped);
}

#if defined(SIGHUP)
TEST_F(TestApp, test_signal_reload)
{
    if constexpr (build::is_emscripten)
        GTEST_SKIP() << "emscripten delivers a signal on its sender thread";

    std::string path = tmp_path("reload.json");
    ASSERT_TRUE(fs::write(path, R"({"sihd": {"signals": {"reload": ["HUP"]}}, "serve": {"port": 9}})").has_value());

    struct
    {
            int port = 80;
    } opts;
    sihd::sys::App app({.name = "reload", .setup_logging = false});
    int reloads = 0;
    app.on_reload([&](void) { reloads++; });
    app.root().add_command("serve", "serve").bind("port", opts.port, "").on_run([&] {
        (void)signal::kill(os::pid(), SIGHUP);
        app.wait_for_termination(Duration(time::milli(200)));
        if (reloads == 0 || app.should_stop())
            app.exit(EXIT_FAILURE);
    });

    ASSERT_EQ(run_app(app, {"--conf", path, "serve"}), 0);
    EXPECT_EQ(reloads, 1);
    (void)fs::remove_file(path);
}

# if defined(SIGUSR2)
TEST_F(TestApp, test_signal_reload_custom)
{
    if constexpr (build::is_emscripten)
        GTEST_SKIP() << "emscripten delivers a signal on its sender thread";

    std::string path = tmp_path("customreload.json");
    ASSERT_TRUE(fs::write(path, R"({"sihd": {"signals": {"reload": ["USR2"]}}})").has_value());

    sihd::sys::App app({.name = "customreload", .setup_logging = false});
    int reloads = 0;
    app.on_reload([&](void) { reloads++; });
    app.root().add_command("run", "run").on_run([&] {
        (void)signal::kill(os::pid(), SIGUSR2);
        app.wait_for_termination(Duration(time::milli(150)));
        if (reloads == 0 || app.should_stop())
            app.exit(EXIT_FAILURE);
    });

    ASSERT_EQ(run_app(app, {"--conf", path, "run"}), 0);
    EXPECT_EQ(reloads, 1);
    (void)fs::remove_file(path);
}
# endif

#endif

#if defined(SIGUSR1)
TEST_F(TestApp, test_signal_added_on_reload)
{
    std::string path = tmp_path("sigreload.json");
    ASSERT_TRUE(fs::write(path, R"({"sihd": {"signals": {"reload": ["HUP"]}}})").has_value());

    sihd::sys::App app({.name = "sigreload", .setup_logging = false});
    app.root().add_command("run", "run").on_run([&] {
        ASSERT_TRUE(fs::write(path, R"({"sihd": {"signals": {"reload": ["HUP"], "ignore": ["USR1"]}}})").has_value());
        ASSERT_TRUE(app.reload());
        (void)signal::kill(os::pid(), SIGUSR1);
        app.wait_for_termination(Duration(time::milli(150)));
        if (app.should_stop())
            app.exit(EXIT_FAILURE);
    });

    ASSERT_EQ(run_app(app, {"--conf", path, "run"}), 0);
    (void)fs::remove_file(path);
}
#endif

#if defined(SIGUSR1)
TEST_F(TestApp, test_signal_removed_on_reload)
{
    ConfigApp app({.name = "signal-reload", .setup_logging = false});
    auto conf = sihd::json::Json::parse(fmt::format(R"({{"signals":{{"ignore":[{}]}}}})", SIGUSR1));
    ASSERT_TRUE(conf);
    ASSERT_TRUE(app.apply_sihd_conf(*conf));
    app.on_conf_reloaded();
    auto empty = sihd::json::Json::parse("{}");
    ASSERT_TRUE(empty);
    ASSERT_TRUE(app.apply_sihd_conf(*empty));
    app.on_conf_reloaded();
    signal::sig_handler previous = nullptr;
    EXPECT_TRUE(signal::handle(SIGUSR1, &previous));
    EXPECT_EQ(previous, SIG_DFL);
    EXPECT_TRUE(signal::unhandle(SIGUSR1));
}

TEST_F(TestApp, test_signal_policy_kept_on_failed_reload)
{
    ConfigApp app({.name = "signal-failed-reload", .setup_logging = false});
    auto conf = sihd::json::Json::parse(fmt::format(R"({{"signals":{{"stop":[{}]}}}})", SIGUSR1));
    ASSERT_TRUE(conf);
    ASSERT_TRUE(app.apply_sihd_conf(*conf));
    app.on_conf_reloaded();
    Defer unhandle([] { (void)signal::unhandle(SIGUSR1); });
    auto refused = sihd::json::Json::parse(R"({"signals":{"nope":[1]}})");
    ASSERT_TRUE(refused);

    EXPECT_FALSE(app.apply_sihd_conf(*refused));
    (void)signal::kill(os::pid(), SIGUSR1);
    app.wait_for_termination(Duration(time::milli(150)));

    EXPECT_TRUE(app.should_stop());
}

TEST_F(TestApp, test_signal_ignore)
{
    std::string path = tmp_path("ignore.json");
    ASSERT_TRUE(fs::write(path, fmt::format(R"({{"sihd": {{"signals": {{"ignore": [{}]}}}}}})", SIGUSR1)).has_value());

    sihd::sys::App app({.name = "ignore", .setup_logging = false});
    app.root().add_command("run", "run").on_run([&] {
        (void)signal::kill(os::pid(), SIGUSR1);
        app.wait_for_termination(Duration(time::milli(150)));
        if (app.should_stop())
            app.exit(EXIT_FAILURE);
    });

    ASSERT_EQ(run_app(app, {"--conf", path, "run"}), 0);
    (void)fs::remove_file(path);
}
#endif

#if defined(SIGUSR1)
TEST_F(TestApp, test_signal_float_conf_rejected)
{
    std::string path = tmp_path("floatsig.json");
    // 2.5 must not silently become signal 2
    ASSERT_TRUE(fs::write(path, R"({"sihd": {"signals": {"ignore": [2.5]}}})").has_value());

    sihd::sys::App app({.name = "floatsig", .setup_logging = false});
    bool ran = false;
    app.root().add_command("run", "run").on_run([&] { ran = true; });

    ASSERT_EQ(run_app(app, {"--conf", path, "run"}), EXIT_FAILURE);
    EXPECT_FALSE(ran);
    (void)fs::remove_file(path);
}
#endif

#if defined(SIGUSR1)
TEST_F(TestApp, test_signal_callback)
{
    if constexpr (build::is_emscripten)
        GTEST_SKIP() << "emscripten delivers a signal on its sender thread";

    std::string path = tmp_path("callback.json");
    ASSERT_TRUE(fs::write(path, R"({"sihd": {"signals": {"callback": ["USR2"]}}})").has_value());

    sihd::sys::App app({.name = "callback", .setup_logging = false});
    int signaled = 0;
    app.on_signal([&](int sig) {
        if (sig == SIGUSR2)
            signaled++;
    });
    app.root().add_command("run", "run").on_run([&] {
        (void)signal::kill(os::pid(), SIGUSR2);
        app.wait_for_termination(Duration(time::milli(150)));
        if (signaled == 0)
            app.exit(EXIT_FAILURE);
    });

    ASSERT_EQ(run_app(app, {"--conf", path, "run"}), 0);
    (void)fs::remove_file(path);
}

#endif

TEST_F(TestApp, test_daemon_keys)
{
    std::string path = tmp_path("daemon.json");
    ASSERT_TRUE(fs::write(path, R"({"sihd": {"daemon": {"working_dir": "/tmp"}}})").has_value());

    sihd::sys::App app({.name = "daemon", .setup_logging = false});
    app.root().add_command("run", "run").on_run([] {});

    ASSERT_EQ(run_app(app, {"--conf", path, "run"}), 0);
    if constexpr (build::is_windows == false && build::is_emscripten == false)
    {
        EXPECT_TRUE(app.daemon().supported);
    }
    EXPECT_EQ(app.daemon().working_dir(), "/tmp");
    (void)fs::remove_file(path);
}

TEST_F(TestApp, test_daemon_umask)
{
    if constexpr (!sihd::sys::Daemon::supported)
        GTEST_SKIP() << "no daemon on this platform";

    std::string path = tmp_path("daemon_umask.json");
    Defer remove_conf([&] { (void)fs::remove_file(path); });

    ASSERT_TRUE(fs::write(path, R"({"sihd": {"daemon": {"umask": "0027"}}})").has_value());
    sihd::sys::App app({.name = "daemon-umask", .setup_logging = false});
    app.root().add_command("run", "run").on_run([] {});
    ASSERT_EQ(run_app(app, {"--conf", path, "run"}), 0);
    EXPECT_EQ(app.daemon().umask(), 0027u);

    ASSERT_TRUE(fs::write(path, R"({"sihd": {"daemon": {"umask": "rwx"}}})").has_value());
    sihd::sys::App refused({.name = "daemon-umask-refused", .setup_logging = false});
    refused.root().add_command("run", "run").on_run([] {});
    EXPECT_NE(run_app(refused, {"--conf", path, "run"}), 0);
}

TEST_F(TestApp, test_daemon_unknown_user)
{
    std::string path = tmp_path("baduser.json");
    ASSERT_TRUE(fs::write(path, R"({"sihd": {"daemon": {"user": "sihd_no_such_user"}}})").has_value());

    sihd::sys::App app({.name = "baduser", .setup_logging = false});
    bool ran = false;
    app.root().add_command("run", "run").on_run([&] { ran = true; });

    EXPECT_EQ(run_app(app, {"--conf", path, "run"}), EXIT_FAILURE);
    EXPECT_FALSE(ran);
    (void)fs::remove_file(path);
}

TEST_F(TestApp, test_daemon_unknown_group_keeps_the_user)
{
    if constexpr (build::is_statically_linked)
        GTEST_SKIP() << "the daemon user/group conf resolves through NSS, unavailable in static binaries";

    const std::string user_name = sihd::sys::user::name().value_or("");
    ASSERT_FALSE(user_name.empty());
    std::string path = tmp_path("badgroup.json");
    ASSERT_TRUE(fs::write(path,
                          fmt::format(R"({{"sihd": {{"daemon": {{"user": "{}", "group": "sihd_no_such_group"}}}}}})",
                                      user_name))
                    .has_value());
    sihd::sys::App app({.name = "badgroup", .setup_logging = false});
    app.root().add_command("run", "run").on_run([] {});

    EXPECT_EQ(run_app(app, {"--conf", path, "run"}), EXIT_FAILURE);

    EXPECT_FALSE(app.daemon().user_id().valid());
    (void)fs::remove_file(path);
}

TEST_F(TestApp, test_service_loop)
{
    sihd::sys::App app({.name = "loop", .setup_logging = false});
    TestService service;
    app.root().add_command("run", "run").on_run([&] {
        EXPECT_TRUE(service.start());
        app.wait_for_termination(Duration(time::milli(150)));
        EXPECT_TRUE(service.stop());
        if (service.started == false || service.stopped == false)
            app.exit(EXIT_FAILURE);
    });

    ASSERT_EQ(run_app(app, {"run"}), 0);
}

TEST_F(TestApp, test_log_file)
{
    if constexpr (build::is_statically_linked && !SIHD_FACTORY_TABLE)
        GTEST_SKIP() << "no factory resolution in this build";
    std::string log_path = tmp_path("app.log");
    std::string path = tmp_path("logconf.json");
    ASSERT_TRUE(
        fs::write(
            path,
            fmt::format(
                R"({{"sihd": {{"logging": {{"sinks": [{{"logger": "LoggerFile", "name": "app_log", "path": "{}"}}]}}}}}})",
                log_path))
            .has_value());

    {
        sihd::sys::App app({.name = "logfile", .setup_logging = true});
        app.root().add_command("emit", "emit").on_run([] { SIHD_LOG(info, "FILEMSG"); });

        ASSERT_EQ(run_app(app, {"--conf", path, "emit"}), 0);
    }
    auto content = fs::read_all(log_path);
    ASSERT_TRUE(content.has_value());
    EXPECT_NE(content->find("FILEMSG"), std::string::npos);
    (void)fs::remove_file(path);
    (void)fs::remove_file(log_path);
}

TEST_F(TestApp, test_log_file_level)
{
    if constexpr (build::is_statically_linked && !SIHD_FACTORY_TABLE)
        GTEST_SKIP() << "no factory resolution in this build";
    std::string log_path = tmp_path("filevel.log");
    std::string path = tmp_path("filevel.json");
    ASSERT_TRUE(fs::write(
        path,
        fmt::format(
            R"({{"sihd": {{"logging": {{"level": "info", "sinks": [{{"logger": "LoggerFile", "name": "app_log", "path": "{}"}}]}}}}}})",
            log_path)));

    {
        sihd::sys::App app({.name = "filevel", .setup_logging = true});
        app.root().add_command("emit", "emit").on_run([] {
            SIHD_LOG(debug, "DEBUGMSG");
            SIHD_LOG(info, "INFOMSG");
        });

        ASSERT_EQ(run_app(app, {"--conf", path, "emit"}), 0);
    }
    auto content = fs::read_all(log_path);
    ASSERT_TRUE(content.has_value());
    EXPECT_NE(content->find("INFOMSG"), std::string::npos);
    EXPECT_EQ(content->find("DEBUGMSG"), std::string::npos);
    (void)fs::remove_file(path);
    (void)fs::remove_file(log_path);
}

TEST_F(TestApp, test_log_file_reload)
{
    if constexpr (build::is_statically_linked && !SIHD_FACTORY_TABLE)
        GTEST_SKIP() << "no factory resolution in this build";
    std::string log_path1 = tmp_path("reload1.log");
    std::string log_path2 = tmp_path("reload2.log");
    std::string path = tmp_path("logreload.json");
    ASSERT_TRUE(
        fs::write(
            path,
            fmt::format(
                R"({{"sihd": {{"logging": {{"sinks": [{{"logger": "LoggerFile", "name": "first", "path": "{}"}}]}}}}}})",
                log_path1))
            .has_value());

    {
        sihd::sys::App app({.name = "logreload", .setup_logging = true});
        std::string msg = "FIRSTMSG";
        app.root().add_command("emit", "emit").on_run([&] { SIHD_LOG(info, "{}", msg); });

        ASSERT_EQ(run_app(app, {"--conf", path, "emit"}), 0);
        ASSERT_TRUE(
            fs::write(
                path,
                fmt::format(
                    R"({{"sihd": {{"logging": {{"sinks": [{{"logger": "LoggerFile", "name": "second", "path": "{}"}}]}}}}}})",
                    log_path2))
                .has_value());
        msg = "SECONDMSG";
        ASSERT_TRUE(app.reload());
        EXPECT_EQ(app.evaluate(std::vector<std::string> {"emit"}), 0);
    }
    auto first = fs::read_all(log_path1);

    ASSERT_TRUE(first.has_value());
    EXPECT_NE(first->find("FIRSTMSG"), std::string::npos);
    EXPECT_EQ(first->find("SECONDMSG"), std::string::npos);
    auto second = fs::read_all(log_path2);
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(second->find("SECONDMSG"), std::string::npos);
    (void)fs::remove_file(path);
    (void)fs::remove_file(log_path1);
    (void)fs::remove_file(log_path2);
}

TEST_F(TestApp, test_log_console_opt_out)
{
    if constexpr (build::is_statically_linked && !SIHD_FACTORY_TABLE)
        GTEST_SKIP() << "no factory resolution in this build";
    std::string log_path = tmp_path("noconsole.log");
    std::string path = tmp_path("noconsole.json");
    ASSERT_TRUE(fs::write(
        path,
        fmt::format(
            R"({{"sihd": {{"logging": {{"sinks": [{{"logger": "LoggerFile", "name": "app_log", "path": "{}"}}]}}}}}})",
            log_path)));

    {
        LogCheckApp app({.name = "noconsole"});
        app.root().add_command("emit", "emit").on_run([] { SIHD_LOG(info, "NOCONSOLEMSG"); });

        ASSERT_EQ(run_app(app, {"--conf", path, "emit"}), 0);
        EXPECT_EQ(app.logger(), nullptr);
    }
    auto content = fs::read_all(log_path);
    ASSERT_TRUE(content.has_value());
    EXPECT_NE(content->find("NOCONSOLEMSG"), std::string::npos);
    (void)fs::remove_file(path);
    (void)fs::remove_file(log_path);
}

TEST_F(TestApp, test_log_console_option)
{
    LogCheckApp app({.name = "noconsoleopt", .default_logger = false});
    bool ran = false;
    app.root().add_command("run", "run").on_run([&] { ran = true; });

    ASSERT_EQ(run_app(app, {"run"}), 0);
    EXPECT_TRUE(ran);
    EXPECT_EQ(app.logger(), nullptr);
}

TEST_F(TestApp, test_log_sink_refused)
{
    {
        sihd::sys::App app({.name = "badlinked"});
        app.set_conf_loader(
            []() { return std::string(R"({"sihd": {"logging": {"sinks": [{"logger": "Nope", "name": "nope"}]}}})"); });
        app.root().add_command("run", "run").on_run([] {});
        EXPECT_EQ(run_app(app, {"run"}), EXIT_FAILURE);
        EXPECT_EQ(app.state(), CliApp::State::error);
    }
    {
        sihd::sys::App app({.name = "badplugin"});
        app.set_conf_loader([]() {
            return std::string(
                R"({"sihd": {"logging": {"sinks": [{"logger": "Nope", "name": "nope", "plugin": "nope_lib"}]}}})");
        });
        app.root().add_command("run", "run").on_run([] {});
        EXPECT_EQ(run_app(app, {"run"}), EXIT_FAILURE);
        EXPECT_EQ(app.state(), CliApp::State::error);
    }
}

} // namespace test
