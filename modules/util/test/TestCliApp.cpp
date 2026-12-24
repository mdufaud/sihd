#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <sihd/util/CliApp.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Handler.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/LoggerAsync.hpp>
#include <sihd/util/LoggerConsole.hpp>
#include <sihd/util/LoggerManager.hpp>
#include <sihd/util/LoggerStream.hpp>
#include <sihd/util/build.hpp>
#include <sihd/util/str.hpp>
#include <sihd/util/time.hpp>

#if !defined(__SIHD_WINDOWS__) && !defined(__SIHD_EMSCRIPTEN__)
# include <fcntl.h>
# include <unistd.h>
#endif

namespace test
{
SIHD_LOGGER;
using namespace sihd::util;

namespace
{

std::filesystem::path unique_temp_path(const std::string & suffix)
{
    const std::string test_name = ::testing::UnitTest::GetInstance()->current_test_info()->name();
    return std::filesystem::temp_directory_path()
           / fmt::format("sihd_{}_{}{}", test_name, str::generate_random_printable(8), suffix);
}

int run_app(CliApp & app, const std::vector<std::string> & args)
{
    std::vector<char *> argv;
    argv.push_back(const_cast<char *>("prog"));
    for (const std::string & arg : args)
        argv.push_back(const_cast<char *>(arg.c_str()));
    return app.run((int)argv.size(), argv.data());
}

#if !defined(__SIHD_WINDOWS__) && !defined(__SIHD_EMSCRIPTEN__)
struct TtyRun
{
        int status = -1;
        std::string output;
};

// runs the app with stdout and stderr on a pseudo terminal, nullopt when none can be opened
std::optional<TtyRun> run_app_on_tty(CliApp & app, const std::vector<std::string> & args)
{
    const int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0)
        return std::nullopt;
    const int slave = grantpt(master) == 0 && unlockpt(master) == 0 ? open(ptsname(master), O_RDWR | O_NOCTTY) : -1;
    if (slave < 0)
    {
        close(master);
        return std::nullopt;
    }

    TtyRun run;
    std::jthread reader([master, &run] {
        std::array<char, 4096> buffer {};
        ssize_t size = 0;
        while ((size = read(master, buffer.data(), buffer.size())) > 0)
            run.output.append(buffer.data(), static_cast<size_t>(size));
    });
    std::fflush(stdout);
    std::fflush(stderr);
    const int saved_stdout = dup(STDOUT_FILENO);
    const int saved_stderr = dup(STDERR_FILENO);
    dup2(slave, STDOUT_FILENO);
    dup2(slave, STDERR_FILENO);

    run.status = run_app(app, args);

    std::fflush(stdout);
    std::fflush(stderr);
    dup2(saved_stdout, STDOUT_FILENO);
    dup2(saved_stderr, STDERR_FILENO);
    close(saved_stdout);
    close(saved_stderr);
    close(slave);
    reader.join();
    close(master);
    return run;
}
#endif

int eval(CliApp & app, std::vector<std::string> args)
{
    return app.evaluate(args);
}

void set_env(const char *name, const char *value)
{
#if defined(__SIHD_WINDOWS__)
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

void unset_env(const char *name)
{
#if defined(__SIHD_WINDOWS__)
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

} // namespace

// sends the default logging to stdout; the base install_logging applies the level filter
class TestLogApp: public CliApp
{
    public:
        using CliApp::CliApp;
        using CliApp::logger;
        using CliApp::sinks;

    protected:
        ALogger *create_default_logger() override { return new LoggerStream(stdout); }

        ALogger *create_logger_sink(const std::string & plugin,
                                    const std::string & type,
                                    const std::string & name,
                                    Node *parent) override
        {
            if (!plugin.empty() || type != "console")
                return nullptr;
            return new LoggerConsole(name, parent);
        }
};

// records every lifecycle hook with the state it ran in
class HookApp: public CliApp
{
    public:
        using CliApp::CliApp;

        std::vector<std::string> hooks;

    protected:
        void on_boot() override { hooks.push_back("boot:" + this->state_str()); }
        void on_configure() override { hooks.push_back("configure:" + this->state_str()); }
        void on_run() override { hooks.push_back("run:" + this->state_str()); }
        void on_terminate() override { hooks.push_back("terminate:" + this->state_str()); }
        void on_halt() override { hooks.push_back("halt:" + this->state_str()); }
        void on_fail() override { hooks.push_back("fail:" + this->state_str()); }
};

// keeps the base logging setup, exposing what install_logging installed
class LogSpyApp: public CliApp
{
    public:
        using CliApp::CliApp;

        using CliApp::install_logging;
        using CliApp::logger;
};

class TestCliApp: public ::testing::Test
{
    protected:
        TestCliApp()
        {
            LoggerManager::set_level(LogLevel::debug);
            LoggerManager::stream();
        }

        virtual ~TestCliApp()
        {
            // a --log-level app leaves the global gate tightened: reset it for the next suite
            LoggerManager::set_level(LogLevel::debug);
            LoggerManager::clear_loggers();
        }

        virtual void SetUp() {}

        virtual void TearDown() {}
};

TEST_F(TestCliApp, test_evaluate_dispatch)
{
    CliApp app({.name = "eval", .setup_logging = false});
    app.root().add_command("serve", "serve").on_run([] { throw CliApp::Exit(7); });

    EXPECT_EQ(eval(app, {"serve"}), 7);
    // evaluation can be repeated without keeping parse state
    EXPECT_EQ(eval(app, {"serve"}), 7);

    // a node without on_run prints its help
    app.root().add_command("info", "info");
    EXPECT_EQ(eval(app, {"info"}), EXIT_SUCCESS);
    EXPECT_NE(eval(app, {"nope"}), EXIT_SUCCESS);
    EXPECT_NE(eval(app, {"--nope", "serve"}), EXIT_SUCCESS);
}

TEST_F(TestCliApp, test_evaluate_string_quotes)
{
    CliApp app({.name = "quotes", .setup_logging = false});
    std::string name;
    app.root().add_command("get", "get").bind_positional("name", name, "a name").on_run([&] {
        if (name != "mon service")
            app.exit(EXIT_FAILURE);
    });

    EXPECT_EQ(app.evaluate("get \"mon service\""), EXIT_SUCCESS);
    EXPECT_EQ(app.evaluate("get 'mon service'"), EXIT_SUCCESS);
    // the escape char only protects enclosures, not the delimiter
    EXPECT_EQ(app.evaluate("get \"mon\\ service\""), EXIT_SUCCESS);
    EXPECT_NE(app.evaluate("get mon service"), EXIT_SUCCESS);
}

TEST_F(TestCliApp, test_precedence_struct_json)
{
    struct
    {
            std::string host = "localhost";
            int port = 8080;
            bool secure = false;
    } opts;

    CliApp app({.name = "prec", .setup_logging = false});
    std::string result;
    Command & serve = app.root().add_command("serve", "serve");
    serve.bind("host", opts.host, "");
    serve.bind("port", opts.port, "");
    serve.bind("secure", opts.secure, "");
    serve.on_run([&] { result = fmt::format("{}:{}{}", opts.host, opts.port, opts.secure ? "s" : ""); });
    app.set_conf_loader([] { return std::string(R"({"serve": {"host": "confhost", "port": 9090}})"); });

    ASSERT_EQ(run_app(app, {"serve"}), 0);
    EXPECT_EQ(result, "confhost:9090");
}

TEST_F(TestCliApp, test_precedence_cli_over_json)
{
    struct
    {
            std::string host = "localhost";
            int port = 8080;
    } opts;

    CliApp app({.name = "prec", .setup_logging = false});
    std::string result;
    Command & serve = app.root().add_command("serve", "serve");
    serve.bind("host", opts.host, "");
    serve.bind("port", opts.port, "");
    serve.on_run([&] { result = fmt::format("{}:{}", opts.host, opts.port); });
    app.set_conf_loader([] { return std::string(R"({"serve": {"host": "confhost", "port": 9090}})"); });

    ASSERT_EQ(run_app(app, {"serve", "--port", "1234"}), 0);
    // json still applies where cli did not speak
    EXPECT_EQ(result, "confhost:1234");
}

TEST_F(TestCliApp, test_precedence_set_overrides)
{
    struct
    {
            std::string host = "localhost";
            int port = 8080;
            bool secure = false;
    } opts;

    CliApp app({.name = "prec", .setup_logging = false});
    std::string result;
    Command & serve = app.root().add_command("serve", "serve");
    serve.bind("host", opts.host, "");
    serve.bind("port", opts.port, "");
    serve.bind("secure", opts.secure, "");
    serve.on_run([&] { result = fmt::format("{}:{}{}", opts.host, opts.port, opts.secure ? "s" : ""); });
    app.set_conf_loader([] { return std::string(R"({"serve": {"host": "confhost", "port": 9090}})"); });

    ASSERT_EQ(run_app(app, {"--set", "serve.port=7777", "--set", "serve.secure=true", "serve"}), 0);
    EXPECT_EQ(result, "confhost:7777s");
}

TEST_F(TestCliApp, test_conf_and_set_errors)
{
    struct
    {
            int port = 8080;
    } opts;

    CliApp app({.name = "err", .setup_logging = false});
    Command & serve = app.root().add_command("serve", "serve");
    serve.bind("port", opts.port, "");
    serve.on_run([] {});

    app.set_conf_loader([] { return std::string(R"({"serve": {"nope": 1}})"); });
    EXPECT_EQ(run_app(app, {"serve"}), EXIT_FAILURE);
    EXPECT_EQ(app.state(), CliApp::State::error);

    CliApp app2({.name = "err", .setup_logging = false});
    app2.root().add_command("serve", "serve").bind("port", opts.port, "").on_run([] {});
    EXPECT_EQ(run_app(app2, {"--set", "serve.nope=1", "serve"}), EXIT_FAILURE);

    CliApp app3({.name = "err", .setup_logging = false});
    app3.root().add_command("serve", "serve").bind("port", opts.port, "").on_run([] {});
    EXPECT_EQ(run_app(app3, {"--set", "serve.port=abc", "serve"}), EXIT_FAILURE);
}

TEST_F(TestCliApp, test_help_interception)
{
    CliApp app({.name = "help", .setup_logging = false});
    app.root().add_command("get", "get values").add_command("stat", "statistics");

    testing::internal::CaptureStdout();
    EXPECT_EQ(eval(app, {"help"}), EXIT_SUCCESS);
    std::string root_help = testing::internal::GetCapturedStdout();
    EXPECT_NE(root_help.find("get values"), std::string::npos);

    testing::internal::CaptureStdout();
    EXPECT_EQ(eval(app, {"get", "stat", "help"}), EXIT_SUCCESS);
    std::string stat_help = testing::internal::GetCapturedStdout();
    EXPECT_NE(stat_help.find("statistics"), std::string::npos);
    EXPECT_EQ(stat_help.find("get values"), std::string::npos);
}

TEST_F(TestCliApp, test_help_interception_option_value)
{
    CliApp app({.name = "helpval", .setup_logging = false});
    std::string conf;
    std::string ran;
    app.root().bind("conf", conf, "conf path");
    app.root().add_command("stat", "statistics").on_run([&] { ran = "stat"; });

    // "help" consumed as an option value is not the help command
    EXPECT_EQ(eval(app, {"--conf", "help", "stat"}), EXIT_SUCCESS);
    EXPECT_EQ(conf, "help");
    EXPECT_EQ(ran, "stat");

    conf.clear();
    EXPECT_EQ(eval(app, {"--conf=help", "stat"}), EXIT_SUCCESS);
    EXPECT_EQ(conf, "help");
    EXPECT_EQ(ran, "stat");

    testing::internal::CaptureStdout();
    EXPECT_EQ(eval(app, {"help"}), EXIT_SUCCESS);
    std::string root_help = testing::internal::GetCapturedStdout();
    EXPECT_NE(root_help.find("statistics"), std::string::npos);
}

TEST_F(TestCliApp, test_help_interception_positional)
{
    CliApp app({.name = "poshelp", .setup_logging = false});
    std::string name;
    bool ran = false;
    app.root().add_command("get", "get values").bind_positional("name", name, "a name").on_run([&] {
        ran = true;
        if (name != "help")
            app.exit(EXIT_FAILURE);
    });

    // "help" as a positional value is not a help request
    EXPECT_EQ(eval(app, {"get", "help"}), EXIT_SUCCESS);
    EXPECT_TRUE(ran);
}

TEST_F(TestCliApp, test_option_value_dash_prefix)
{
    CliApp app({.name = "dashval", .setup_logging = false});
    std::string conf;
    bool ran = false;
    app.root().bind("conf", conf, "conf path");
    app.root().add_command("stat", "statistics").on_run([&] { ran = true; });

    // a dash-prefixed token is consumed as an option value, exactly like CLI11
    EXPECT_EQ(eval(app, {"--conf", "--nope", "stat"}), EXIT_SUCCESS);
    EXPECT_EQ(conf, "--nope");
    EXPECT_TRUE(ran);
}

namespace
{

struct CompletionVars
{
        std::string name;
        std::string url;
        bool force = false;
        std::string removed;
};

void add_completion_commands(CliApp & app, CompletionVars & vars)
{
    Command & service = app.root().add_command("service", "manage services");
    service.bind("name", vars.name, "the service name").bind("force", vars.force, "force the action");
    service.add_command("add", "add a service").bind("url", vars.url, "the service url");
    service.add_command("remove", "remove a service").bind_positional("name", vars.removed, "the service to remove");
}

// the candidates the completion of the static script computes for words, the last one being completed
std::string complete_with_bash(const std::string & script, const std::vector<std::string> & words)
{
    const std::filesystem::path script_path = unique_temp_path("_completion.sh");
    const std::filesystem::path driver_path = unique_temp_path("_completion_driver.sh");
    Defer cleanup([&] {
        std::filesystem::remove(script_path);
        std::filesystem::remove(driver_path);
    });
    {
        std::ofstream file(script_path);
        file << script;
    }
    std::string quoted;
    for (const std::string & word : words)
        quoted += fmt::format("'{}' ", word);
    {
        std::ofstream file(driver_path);
        file << fmt::format("source '{}'\nCOMP_WORDS=({})\nCOMP_CWORD={}\n_my_app\n"
                            "[[ ${{#COMPREPLY[@]}} -gt 0 ]] && printf '%s\\n' \"${{COMPREPLY[@]}}\"\n",
                            script_path.string(),
                            quoted,
                            words.size() - 1);
    }
    std::string out;
    FILE *pipe = popen(fmt::format("bash '{}'", driver_path.string()).c_str(), "r");
    if (pipe == nullptr)
        return "";
    char buffer[512];

    size_t read = 0;
    while ((read = fread(buffer, 1, sizeof(buffer), pipe)) > 0)
        out.append(buffer, read);
    pclose(pipe);
    return out;
}

// the candidates of a __complete call, trailing empty lines removed
std::vector<std::string> complete_lines(CliApp & app, const std::vector<std::string> & args)
{
    testing::internal::CaptureStdout();
    EXPECT_EQ(app.evaluate(args), EXIT_SUCCESS);
    std::string out = testing::internal::GetCapturedStdout();
    std::vector<std::string> lines = str::split(out, '\n');
    while (lines.empty() == false && lines.back().empty())
        lines.pop_back();
    return lines;
}

} // namespace

TEST_F(TestCliApp, test_completion_dump)
{
    CompletionVars vars;
    CliApp app({.name = "my-app", .description = "an app", .version = Version(1, 0), .setup_logging = false});
    add_completion_commands(app, vars);

    // the static dump is the default and registers the sanitized function name
    testing::internal::CaptureStdout();
    EXPECT_EQ(eval(app, {"--generate-bash-completion"}), EXIT_SUCCESS);
    std::string script = testing::internal::GetCapturedStdout();
    EXPECT_NE(script.find("complete -F _my_app -o default \"my-app\""), std::string::npos);
    EXPECT_NE(script.find("__my_app_node"), std::string::npos);
    EXPECT_NE(script.find("__my_app_values"), std::string::npos);
    EXPECT_NE(script.find("commands=\"service help\""), std::string::npos);

    // a node line carries its options plus the ancestors', fallthrough
    std::string add_line;
    for (const std::string & line : str::split(script, '\n'))
    {
        if (line.find("\"service add\")") != std::string::npos)
            add_line = line;
    }
    EXPECT_NE(add_line.find("--url"), std::string::npos);
    EXPECT_NE(add_line.find("--log-level"), std::string::npos);
    EXPECT_NE(add_line.find("--set"), std::string::npos);

    // the dynamic loader queries __complete
    testing::internal::CaptureStdout();
    EXPECT_EQ(eval(app, {"--generate-bash-completion=dynamic"}), EXIT_SUCCESS);
    std::string loader = testing::internal::GetCapturedStdout();
    EXPECT_NE(loader.find("complete -F _my_app -o default \"my-app\""), std::string::npos);
    EXPECT_NE(loader.find("__complete"), std::string::npos);
    EXPECT_EQ(loader.find("__my_app_node"), std::string::npos);

    EXPECT_EQ(eval(app, {"--generate-bash-completion=zsh"}), EXIT_FAILURE);

    // the dump wins at any depth and snapshots the whole tree
    testing::internal::CaptureStdout();
    EXPECT_EQ(eval(app, {"service", "add", "--generate-bash-completion"}), EXIT_SUCCESS);
    std::string deep = testing::internal::GetCapturedStdout();
    EXPECT_EQ(deep, script);

    CliApp nameless({.name = "", .setup_logging = false});
    testing::internal::CaptureStdout();
    EXPECT_EQ(eval(nameless, {"--generate-bash-completion"}), EXIT_SUCCESS);
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "");
}

TEST_F(TestCliApp, test_completion_static_script)
{
    if (build::is_emscripten || std::system("command -v bash > /dev/null 2>&1") != 0)
        GTEST_SKIP() << "Bash subprocesses are not available";
    CompletionVars vars;
    CliApp app({.name = "my-app", .description = "an app", .version = Version(1, 0), .setup_logging = false});
    add_completion_commands(app, vars);

    testing::internal::CaptureStdout();
    EXPECT_EQ(eval(app, {"--generate-bash-completion"}), EXIT_SUCCESS);
    std::string script = testing::internal::GetCapturedStdout();
    testing::internal::CaptureStdout();
    EXPECT_EQ(eval(app, {"--generate-bash-completion=dynamic"}), EXIT_SUCCESS);
    std::string loader = testing::internal::GetCapturedStdout();

    const std::filesystem::path loader_path = unique_temp_path("_loader.sh");
    {
        std::ofstream file(loader_path);
        file << loader;
    }
    EXPECT_EQ(std::system(fmt::format("bash -n '{}'", loader_path.string()).c_str()), 0);
    std::filesystem::remove(loader_path);

    EXPECT_EQ(complete_with_bash(script, {"my-app", ""}), "service\nhelp\n");
    EXPECT_EQ(complete_with_bash(script, {"my-app", "ser"}), "service\n");
    // options and flags on a dash, including the cli11 help option and the completion dump
    EXPECT_EQ(complete_with_bash(script, {"my-app", "--"}),
              "--log-level\n--set\n--help\n--generate-bash-completion\n--version\n");
    // depth: own options plus the ancestors', fallthrough
    EXPECT_EQ(complete_with_bash(script, {"my-app", "service", "add", "--u"}), "--url\n");
    // a value option consumes the next word
    EXPECT_EQ(complete_with_bash(script, {"my-app", "--log-level", "debug", "ser"}), "service\n");
    // known option values, plain and inline
    EXPECT_EQ(complete_with_bash(script, {"my-app", "--log-level", "de"}), "debug\n");
    EXPECT_EQ(complete_with_bash(script, {"my-app", "--log-level=de"}), "--log-level=debug\n");
    EXPECT_EQ(complete_with_bash(script, {"my-app", "--set", ""}), "");
    EXPECT_EQ(complete_with_bash(script, {"my-app", "service", "remove", ""}), "");

    // a positional value keeps the node context: the node options are still offered after it
    std::string after_positional = complete_with_bash(script, {"my-app", "service", "remove", "foo", "--"});
    EXPECT_NE(after_positional.find("--name"), std::string::npos);
    EXPECT_NE(after_positional.find("--force"), std::string::npos);
    EXPECT_EQ(after_positional.find("--url"), std::string::npos);
    EXPECT_EQ(complete_with_bash(script, {"my-app", "service", "remove", "foo", ""}), "");
    EXPECT_EQ(complete_with_bash(script, {"my-app", "--", ""}), "");
}

TEST_F(TestCliApp, test_completion_dynamic_candidates)
{
    CompletionVars vars;
    CliApp app({.name = "my-app", .description = "an app", .version = Version(1, 0), .setup_logging = false});
    add_completion_commands(app, vars);

    EXPECT_EQ(complete_lines(app, {"__complete", ""}), (std::vector<std::string> {"service", "help"}));
    EXPECT_EQ(complete_lines(app, {"__complete", "ser"}), (std::vector<std::string> {"service"}));
    EXPECT_EQ(complete_lines(app, {"__complete", "--v"}), (std::vector<std::string> {"--version"}));
    // depth: own options plus the root ones, fallthrough
    std::vector<std::string> add_opts = complete_lines(app, {"__complete", "service", "add", "--"});
    EXPECT_NE(std::find(add_opts.begin(), add_opts.end(), "--url"), add_opts.end());
    EXPECT_NE(std::find(add_opts.begin(), add_opts.end(), "--set"), add_opts.end());
    EXPECT_EQ(
        complete_lines(app, {"__complete", "--log-level", ""}),
        (std::vector<std::string> {"emergency", "alert", "critical", "error", "warning", "notice", "info", "debug"}));
    EXPECT_EQ(complete_lines(app, {"__complete", "--log-level", "de"}), (std::vector<std::string> {"debug"}));
    EXPECT_EQ(complete_lines(app, {"__complete", "--log-level=de"}), (std::vector<std::string> {"--log-level=debug"}));
    EXPECT_EQ(complete_lines(app, {"__complete", "--set", "x"}), (std::vector<std::string> {}));
    // a consumed value returns to the node candidates
    std::vector<std::string> after_value = complete_lines(app, {"__complete", "--log-level", "debug", ""});

    EXPECT_NE(std::find(after_value.begin(), after_value.end(), "service"), after_value.end());
    EXPECT_EQ(complete_lines(app, {"__complete", "service", "remove", ""}), (std::vector<std::string> {}));
    EXPECT_EQ(complete_lines(app, {"__complete", "--", ""}), (std::vector<std::string> {}));
    app.root().add_command("late", "added later");
    EXPECT_EQ(complete_lines(app, {"__complete", "la"}), (std::vector<std::string> {"late"}));
}

TEST_F(TestCliApp, test_completion_interception_edges)
{
    // a real __complete command shadows the hidden one
    CliApp app({.name = "shadow", .setup_logging = false});
    bool ran = false;
    app.root().add_command("__complete", "own").on_run([&] { ran = true; });
    EXPECT_EQ(eval(app, {"__complete"}), EXIT_SUCCESS);
    EXPECT_TRUE(ran);

    // the dump flag consumed as an option value is not a dump request
    CliApp app2({.name = "my-app", .setup_logging = false});
    std::string conf;
    app2.root().bind("conf", conf, "a conf path");
    app2.root().add_command("service", "manage services");
    testing::internal::CaptureStdout();
    EXPECT_EQ(eval(app2, {"--conf=--generate-bash-completion", "service"}), EXIT_SUCCESS);
    std::string out = testing::internal::GetCapturedStdout();
    EXPECT_EQ(out.find("complete -F"), std::string::npos);
    EXPECT_EQ(conf, "--generate-bash-completion");
}

TEST_F(TestCliApp, test_bare_run_piped_never_emits_completion)
{
    CompletionVars vars;
    CliApp app({.name = "my-app", .description = "an app", .setup_logging = false});
    add_completion_commands(app, vars);
    bool ran = false;
    app.root().add_command("serve", "serve").on_run([&] { ran = true; });

    // captured stdout is not a tty: a bare run prints the root help, only the dump flag emits the script
    testing::internal::CaptureStdout();
    EXPECT_EQ(run_app(app, {}), EXIT_SUCCESS);
    std::string out = testing::internal::GetCapturedStdout();
    EXPECT_EQ(out.find("complete -F"), std::string::npos);
    EXPECT_NE(out.find("SUBCOMMANDS:"), std::string::npos);
    EXPECT_FALSE(ran);

    CliApp dump({.name = "my-app", .setup_logging = false});
    testing::internal::CaptureStdout();
    EXPECT_EQ(run_app(dump, {"--generate-bash-completion"}), EXIT_SUCCESS);
    EXPECT_NE(testing::internal::GetCapturedStdout().find("complete -F _my_app -o default \"my-app\""),
              std::string::npos);

    CliApp app2({.name = "my-app", .setup_logging = false});
    bool ran2 = false;
    app2.root().add_command("serve", "serve").on_run([&] { ran2 = true; });
    testing::internal::CaptureStdout();
    EXPECT_EQ(run_app(app2, {"serve"}), EXIT_SUCCESS);
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "");
    EXPECT_TRUE(ran2);
}

TEST_F(TestCliApp, test_completion_tip_only_on_dump_flag_in_terminal)
{
    if constexpr (build::is_windows || build::is_emscripten)
        GTEST_SKIP() << "no pseudo terminal";
#if !defined(__SIHD_WINDOWS__) && !defined(__SIHD_EMSCRIPTEN__)
    CliApp bare_app({.name = "my-app", .setup_logging = false});
    bare_app.root().add_command("serve", "serve").on_run([] {});
    CliApp help_app({.name = "my-app", .setup_logging = false});
    CliApp dump_app({.name = "my-app", .setup_logging = false});

    auto bare_run = run_app_on_tty(bare_app, {});
    if (!bare_run.has_value())
        GTEST_SKIP() << "no pseudo terminal";
    auto help_run = run_app_on_tty(help_app, {"-h"});
    auto dump_run = run_app_on_tty(dump_app, {"--generate-bash-completion"});

    EXPECT_EQ(bare_run->status, EXIT_SUCCESS);
    EXPECT_EQ(bare_run->output.find("enable bash completion"), std::string::npos);
    ASSERT_TRUE(help_run.has_value());
    EXPECT_EQ(help_run->status, EXIT_SUCCESS);
    EXPECT_EQ(help_run->output.find("enable bash completion"), std::string::npos);
    ASSERT_TRUE(dump_run.has_value());
    EXPECT_EQ(dump_run->status, EXIT_SUCCESS);
    EXPECT_EQ(dump_run->output, "enable bash completion with:\r\n\tsource <(prog --generate-bash-completion)\r\n");
#endif
}

TEST_F(TestCliApp, test_options_scope_and_fallthrough)
{
    struct
    {
            int port = 1;
    } opts;

    CliApp app({.name = "scope", .setup_logging = false});
    app.root().add_command("serve", "serve").bind("port", opts.port, "").on_run([] {});

    // --port only exists below serve
    EXPECT_NE(eval(app, {"--port", "1"}), EXIT_SUCCESS);
    // sihd options stay reachable at any depth
    EXPECT_EQ(eval(app, {"serve", "--log-level", "debug"}), EXIT_SUCCESS);
}

TEST_F(TestCliApp, test_conf_loader_error)
{
    CliApp app({.name = "loaderr", .setup_logging = false});
    bool ran = false;
    app.root().add_command("serve", "serve").on_run([&] { ran = true; });
    app.set_conf_loader([]() -> std::string { throw std::runtime_error("cannot read conf"); });

    EXPECT_EQ(run_app(app, {"serve"}), EXIT_FAILURE);
    EXPECT_EQ(app.state(), CliApp::State::error);
    EXPECT_FALSE(ran);
}

TEST_F(TestCliApp, test_reload)
{
    struct
    {
            int port = 8080;
    } opts;

    CliApp app({.name = "reload", .setup_logging = false});
    int reloads = 0;
    std::string conf = R"({"serve": {"port": 9}})";
    app.on_reload([&](void) { reloads++; });
    app.root().add_command("serve", "serve").bind("port", opts.port, "").on_run([] {});
    app.set_conf_loader([&conf] { return conf; });

    // no reload without a loader: a no-op succeeds
    CliApp noloader({.name = "nol", .setup_logging = false});
    EXPECT_TRUE(noloader.reload());

    // cli wins over the conf, and a cli value given at boot is kept across reloads
    ASSERT_EQ(run_app(app, {"serve", "--port", "5"}), 0);
    EXPECT_EQ(opts.port, 5);
    ASSERT_TRUE(app.reload());
    EXPECT_EQ(opts.port, 5);
    EXPECT_EQ(reloads, 1);

    conf = R"({"serve": {"port": 11}})";
    ASSERT_TRUE(app.reload());
    // --set/--cli are boot-time: the conf replay does not override the cli value
    EXPECT_EQ(opts.port, 5);
    EXPECT_EQ(reloads, 2);

    // an empty conf is a no-op as well
    conf = "";
    ASSERT_TRUE(app.reload());
    EXPECT_EQ(opts.port, 5);
    EXPECT_EQ(reloads, 2);
}

TEST_F(TestCliApp, test_failed_reload_keeps_values)
{
    struct
    {
            int port = 8080;
            int other = 3;
    } opts;

    CliApp app({.name = "reload-failed", .setup_logging = false});
    std::string conf = R"({"serve": {"port": 9}})";
    app.root().add_command("serve", "serve").bind("port", opts.port, "").bind("other", opts.other, "").on_run([] {});
    app.set_conf_loader([&conf] { return conf; });
    ASSERT_EQ(run_app(app, {"serve", "--port", "5"}), 0);

    conf = R"({"serve": {"other": 77, "port": 11, "zzz": 1}})";
    EXPECT_FALSE(app.reload());

    EXPECT_EQ(opts.port, 5);
    EXPECT_EQ(opts.other, 3);
}

TEST_F(TestCliApp, test_failed_reload_keeps_log_sinks)
{
    TestLogApp app({.name = "reload-sinks", .setup_logging = true});
    std::string conf = "{}";
    app.set_conf_loader([&conf] { return conf; });
    app.root().add_command("emit", "emit").on_run([] {});
    ASSERT_EQ(run_app(app, {"emit"}), 0);

    conf = R"({"sihd": {"logging": {"sinks": [{"logger": "console", "name": "errors"}]}}, "zzz": 1})";
    EXPECT_FALSE(app.reload());

    conf = "{}";
    EXPECT_TRUE(app.reload());

    EXPECT_NE(app.logger(), nullptr);
    EXPECT_EQ(app.sinks().get_child<ALogger>("errors"), nullptr);
}

TEST_F(TestCliApp, test_conf_out_of_range_integer_refused)
{
    struct
    {
            uint8_t level = 1;
            uint32_t count = 2;
    } opts;

    for (const std::string conf : {R"({"serve": {"level": 300}})", R"({"serve": {"count": -1}})"})
    {
        CliApp app({.name = "range", .setup_logging = false});
        Command & serve = app.root().add_command("serve", "serve");
        serve.bind("level", opts.level, "").bind("count", opts.count, "").on_run([] {});
        app.set_conf_loader([&conf] { return conf; });

        EXPECT_EQ(run_app(app, {"serve"}), EXIT_FAILURE) << conf;
    }

    EXPECT_EQ(opts.level, 1);
    EXPECT_EQ(opts.count, 2u);
}

TEST_F(TestCliApp, test_json_conf_over_cli_after_reload_without_cli)
{
    struct
    {
            int port = 8080;
    } opts;

    CliApp app({.name = "reload", .setup_logging = false});
    std::string conf = R"({"serve": {"port": 9}})";
    app.root().add_command("serve", "serve").bind("port", opts.port, "").on_run([] {});
    app.set_conf_loader([&conf] { return conf; });

    ASSERT_EQ(run_app(app, {"serve"}), 0);
    EXPECT_EQ(opts.port, 9);
    conf = R"({"serve": {"port": 11}})";
    ASSERT_TRUE(app.reload());
    EXPECT_EQ(opts.port, 11);
}

TEST_F(TestCliApp, test_set_override_survives_reload)
{
    struct
    {
            int port = 8080;
    } opts;

    CliApp app({.name = "setreload", .setup_logging = false});
    std::string conf = R"({"serve": {"port": 9}})";
    app.root().add_command("serve", "serve").bind("port", opts.port, "").on_run([] {});
    app.set_conf_loader([&conf] { return conf; });

    // --set is the strongest override at boot
    ASSERT_EQ(run_app(app, {"--set", "serve.port=7777", "serve"}), 0);
    EXPECT_EQ(opts.port, 7777);

    // the conf replay must not revert it
    conf = R"({"serve": {"port": 11}})";
    ASSERT_TRUE(app.reload());
    EXPECT_EQ(opts.port, 7777);
}

TEST_F(TestCliApp, test_wait_for_termination_timeout)
{
    CliApp app({.name = "wait", .setup_logging = false});
    app.stop();

    // already stopped: returns immediately
    auto start0 = std::chrono::steady_clock::now();
    app.wait_for_termination(std::nullopt);
    auto ms0 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start0).count();
    EXPECT_LT(ms0, 50);

    CliApp app2({.name = "wait", .setup_logging = false});
    auto start = std::chrono::steady_clock::now();
    app2.wait_for_termination(Duration(time::milli(200)));
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    EXPECT_GE(ms, 150);
    EXPECT_FALSE(app2.should_stop());
}

TEST_F(TestCliApp, test_stop_from_thread)
{
    HookApp app({.name = "stop", .setup_logging = false});
    std::thread thread([&app] {
        time::msleep(150);
        app.stop();
    });
    app.wait_for_termination(std::nullopt);
    thread.join();
    EXPECT_TRUE(app.should_stop());
    // stop() only requests termination: no boot, no hook, no state change
    EXPECT_TRUE(app.hooks.empty());
    EXPECT_EQ(app.state(), CliApp::State::none);
}

TEST_F(TestCliApp, test_loop_step)
{
    CliApp app({.name = "loop", .setup_logging = false});
    int rounds = 0;
    app.loop(Duration(time::milli(1)), [&rounds] { return ++rounds < 3; });
    EXPECT_EQ(rounds, 3);
    EXPECT_FALSE(app.should_stop());
}

TEST_F(TestCliApp, test_states_and_observer)
{
    CliApp app({.name = "states", .setup_logging = false});
    std::vector<CliApp::State> states;
    Handler<CliApp *> handler([&](CliApp *observed) { states.push_back(observed->state()); });
    app.add_observer(&handler);
    app.root().add_command("serve", "serve").on_run([] {});

    ASSERT_EQ(run_app(app, {"serve"}), 0);
    ASSERT_EQ(states.size(), 5u);
    EXPECT_EQ(states[0], CliApp::State::loading);
    EXPECT_EQ(states[1], CliApp::State::configured);
    EXPECT_EQ(states[2], CliApp::State::running);
    EXPECT_EQ(states[3], CliApp::State::stopping);
    EXPECT_EQ(states[4], CliApp::State::stopped);
    EXPECT_EQ(app.state(), CliApp::State::stopped);
    EXPECT_EQ(app.state_str(), "stopped");
    app.remove_observer(&handler);
}

TEST_F(TestCliApp, test_lifecycle_hooks)
{
    HookApp app({.name = "hooks", .setup_logging = false});
    app.root().add_command("serve", "serve").on_run([] {});

    // each transition drives its hook, in the state it entered
    ASSERT_EQ(run_app(app, {"serve"}), 0);
    EXPECT_EQ(app.hooks,
              (std::vector<std::string> {"boot:loading",
                                         "configure:configured",
                                         "run:running",
                                         "terminate:stopping",
                                         "halt:stopped"}));

    // help halts without configuring or running
    HookApp help_app({.name = "hooks", .setup_logging = false});
    testing::internal::CaptureStdout();
    EXPECT_EQ(run_app(help_app, {"help"}), 0);
    testing::internal::GetCapturedStdout();
    EXPECT_EQ(help_app.hooks, (std::vector<std::string> {"boot:loading", "halt:stopped"}));

    // a parse error fails the boot
    HookApp fail_app({.name = "hooks", .setup_logging = false});
    EXPECT_NE(run_app(fail_app, {"--nope"}), EXIT_SUCCESS);
    EXPECT_EQ(fail_app.hooks, (std::vector<std::string> {"boot:loading", "fail:error"}));
}

TEST_F(TestCliApp, test_help_run_and_version)
{
    CliApp app({.name = "versioned",
                .description = "a versioned app",
                .version = Version("1.2.3-rc.1"),
                .setup_logging = false});

    testing::internal::CaptureStdout();
    EXPECT_EQ(run_app(app, {"--version"}), 0);
    std::string out = testing::internal::GetCapturedStdout();
    EXPECT_EQ(out, "1.2.3-rc.1\n");
    EXPECT_EQ(app.version(), Version("1.2.3-rc.1"));

    CliApp app2({.name = "versioned",
                 .description = "a versioned app",
                 .version = Version("1.2.3-rc.1"),
                 .setup_logging = false});
    testing::internal::CaptureStdout();
    EXPECT_EQ(run_app(app2, {"help"}), 0);
    out = testing::internal::GetCapturedStdout();
    EXPECT_NE(out.find("a versioned app"), std::string::npos);

    // a second boot is refused
    EXPECT_EQ(run_app(app2, {"help"}), EXIT_FAILURE);
}

TEST_F(TestCliApp, test_log_level)
{
    TestLogApp app({.name = "logs", .setup_logging = true});
    app.root().add_command("emit", "emit").on_run([] {
        SIHD_LOG(debug, "DEBUGMSG");
        SIHD_LOG(info, "INFOMSG");
    });

    testing::internal::CaptureStdout();
    run_app(app, {"--log-level", "error", "emit"});
    std::string error_level_out = testing::internal::GetCapturedStdout();
    EXPECT_EQ(error_level_out.find("DEBUGMSG"), std::string::npos);
    EXPECT_EQ(error_level_out.find("INFOMSG"), std::string::npos);

    TestLogApp app2({.name = "logs", .setup_logging = true});
    app2.root().add_command("emit", "emit").on_run([] { SIHD_LOG(debug, "DEBUGMSG"); });
    testing::internal::CaptureStdout();
    run_app(app2, {"--log-level", "debug", "emit"});
    std::string debug_level_out = testing::internal::GetCapturedStdout();
    EXPECT_NE(debug_level_out.find("DEBUGMSG"), std::string::npos);
}

TEST_F(TestCliApp, test_log_level_unknown_warns)
{
    CliApp app({.name = "badlog", .setup_logging = true});
    app.root().add_command("emit", "emit").on_run([] {});

    testing::internal::CaptureStderr();
    run_app(app, {"--log-level", "nope", "emit"});
    std::string err = testing::internal::GetCapturedStderr();
    EXPECT_NE(err.find("unknown log level"), std::string::npos);
}

TEST_F(TestCliApp, test_logging_console_colors)
{
    unset_env("NO_COLOR");
    set_env("CLICOLOR_FORCE", "1");
    {
        // forced colors even without a tty
        LogSpyApp app({.name = "colors", .setup_logging = false});
        app.install_logging();
        LoggerConsole *console = dynamic_cast<LoggerConsole *>(app.logger());
        ASSERT_NE(console, nullptr);
        EXPECT_TRUE(console->colors());
        EXPECT_TRUE(LoggerManager::get()->has_logger(console));
    }
    // NO_COLOR wins: the dated stream logger takes over
    set_env("NO_COLOR", "1");
    {
        LogSpyApp app({.name = "nocolor", .setup_logging = false});
        app.install_logging();

        EXPECT_NE(dynamic_cast<LoggerStream *>(app.logger()), nullptr);
    }
    unset_env("NO_COLOR");
    unset_env("CLICOLOR_FORCE");
}

TEST_F(TestCliApp, test_logging_console_opt_out)
{
    // opted out: nothing is installed at boot
    LogSpyApp opted_out({.name = "optout", .default_logger = false});
    opted_out.root().add_command("run", "run").on_run([] {});
    EXPECT_EQ(run_app(opted_out, {"run"}), 0);
    EXPECT_EQ(opted_out.logger(), nullptr);

    LogSpyApp app({.name = "uninstall", .setup_logging = false});
    app.install_logging();
    ALogger *logger = app.logger();
    ASSERT_NE(logger, nullptr);
    EXPECT_TRUE(LoggerManager::get()->has_logger(logger));
    app.uninstall_logging();
    EXPECT_FALSE(LoggerManager::get()->has_logger(logger));
    EXPECT_EQ(app.logger(), nullptr);
    // uninstalling twice is a no-op
    app.uninstall_logging();
}

TEST_F(TestCliApp, test_logging_conf)
{
    LogSpyApp app({.name = "conflog"});
    app.set_conf_loader([]() { return std::string(R"({"sihd": {"logging": {"console": false, "level": "debug"}}})"); });
    app.root().add_command("run", "run").on_run([] {});
    // the conf opts out of the console logger
    EXPECT_EQ(run_app(app, {"run"}), 0);
    EXPECT_EQ(app.logger(), nullptr);

    // the reload brings it back
    app.set_conf_loader([]() { return std::string(R"({"sihd": {"logging": {"console": true}}})"); });
    EXPECT_TRUE(app.reload());
    ASSERT_NE(app.logger(), nullptr);
    EXPECT_TRUE(LoggerManager::get()->has_logger(app.logger()));
}

TEST_F(TestCliApp, test_log_sinks_conf)
{
    TestLogApp app({.name = "sinks", .setup_logging = true});
    app.set_conf_loader([] {
        return std::string(R"({"sihd": {"logging": {"sinks": [)"
                           R"({"logger": "console", "name": "errors", "level_lower": "error"},)"
                           R"({"logger": "console", "name": "quiet", "source_regex": "^quiet::.*"})"
                           R"(]}}})");
    });
    app.root().add_command("emit", "emit").on_run([] {});

    ASSERT_EQ(run_app(app, {"emit"}), 0);
    // the sinks conf replaces the default logger
    EXPECT_EQ(app.logger(), nullptr);
    const std::string quiet_source = "quiet::src";
    const std::string any_source = "any::src";
    ALogger *errors = app.sinks().get_child<ALogger>("errors");
    ALogger *quiet = app.sinks().get_child<ALogger>("quiet");

    ASSERT_NE(errors, nullptr);
    ASSERT_NE(quiet, nullptr);
    EXPECT_TRUE(errors->should_filter(LogInfo(any_source, LogLevel::info)));
    EXPECT_FALSE(errors->should_filter(LogInfo(any_source, LogLevel::error)));
    EXPECT_FALSE(errors->should_filter(LogInfo(quiet_source, LogLevel::error)));
    EXPECT_TRUE(quiet->should_filter(LogInfo(quiet_source, LogLevel::error)));
    EXPECT_FALSE(quiet->should_filter(LogInfo(any_source, LogLevel::error)));
    EXPECT_FALSE(quiet->should_filter(LogInfo(any_source, LogLevel::info)));
}

TEST_F(TestCliApp, test_log_sinks_async_conf)
{
    TestLogApp app({.name = "async-sinks", .setup_logging = true});
    app.set_conf_loader([] {
        return std::string(
            R"({"sihd": {"logging": {"sinks": [)"
            R"({"logger": "console", "name": "errors", "async": true, "colors": false, "level_lower": "error"})"
            R"(]}}})");
    });
    app.root().add_command("emit", "emit").on_run([] {});

    ASSERT_EQ(run_app(app, {"emit"}), 0);

    LoggerAsync *errors = dynamic_cast<LoggerAsync *>(app.sinks().get_child("errors"));
    ASSERT_NE(errors, nullptr);
    EXPECT_EQ(errors->name(), "errors");
    EXPECT_TRUE(LoggerManager::get()->has_logger(errors));
    EXPECT_TRUE(errors->should_filter(LogInfo("any::src", LogLevel::info)));
    EXPECT_FALSE(errors->should_filter(LogInfo("any::src", LogLevel::error)));
}

TEST_F(TestCliApp, test_log_conf_refused)
{
    const std::vector<std::string> bad_confs = {
        R"({"sihd": {"logging": {"nope": true}}})",
        R"({"sihd": {"logging": {"console": "yes"}}})",
        R"({"sihd": {"logging": {"level": "errro"}}})",
        R"({"sihd": {"logging": "debug"}})",
        R"({"sihd": {"logging": {"sinks": [{"level_lower": "error"}]}}})",
        R"({"sihd": {"logging": {"sinks": [{"logger": "console", "level_lower": "error"}]}}})",
        R"({"sihd": {"logging": {"sinks": [{"logger": "console", "name": "c", "level_lower": 3}]}}})",
        R"({"sihd": {"logging": {"sinks": [{"logger": "console", "name": "c", "level_lower": "errro"}]}}})",
        R"({"sihd": {"logging": {"sinks": [{"logger": "console", "name": "c", "async": "yes"}]}}})",
    };
    for (const std::string & conf : bad_confs)
    {
        CliApp app({.name = "badlog", .setup_logging = false});
        app.set_conf_loader([&conf]() { return conf; });
        app.root().add_command("run", "run").on_run([] {});
        EXPECT_EQ(run_app(app, {"run"}), EXIT_FAILURE) << conf;
    }

    // a sink the app cannot create or configure is refused at install time
    const std::vector<std::string> bad_sink_confs = {
        // a bare CliApp installs no file sink
        R"({"sihd": {"logging": {"sinks": [{"logger": "file", "name": "f"}]}}})",
        R"({"sihd": {"logging": {"sinks": [{"logger": "console", "name": "c", "nope": "x"}]}}})",
        R"({"sihd": {"logging": {"sinks": [{"logger": "console", "name": "c", "source_regex": "("}]}}})",
    };
    for (const std::string & conf : bad_sink_confs)
    {
        CliApp app({.name = "badlog", .setup_logging = true});
        app.set_conf_loader([&conf]() { return conf; });
        app.root().add_command("run", "run").on_run([] {});
        EXPECT_EQ(run_app(app, {"run"}), EXIT_FAILURE) << conf;
    }

    TestLogApp bad_sink_app({.name = "badsink", .setup_logging = true});
    bad_sink_app.set_conf_loader(
        []() { return std::string(R"({"sihd": {"logging": {"sinks": [{"logger": "file", "name": "f"}]}}})"); });
    bad_sink_app.root().add_command("run", "run").on_run([] {});
    EXPECT_EQ(run_app(bad_sink_app, {"run"}), EXIT_FAILURE);

    TestLogApp colors_app({.name = "sinkcolors", .setup_logging = true});
    colors_app.set_conf_loader([]() {
        return std::string(
            R"({"sihd": {"logging": {"sinks": [{"logger": "console", "name": "console", "colors": false}]}}})");
    });
    colors_app.root().add_command("run", "run").on_run([] {});
    EXPECT_EQ(run_app(colors_app, {"run"}), 0);
    LoggerConsole *sink = dynamic_cast<LoggerConsole *>(colors_app.sinks().get_child("console"));
    ASSERT_NE(sink, nullptr);
    EXPECT_FALSE(sink->colors());

    // the same conf with a clean logging section boots
    CliApp app({.name = "goodlog", .setup_logging = false});
    app.set_conf_loader([]() { return std::string(R"({"sihd": {"logging": {"level": "error"}}})"); });
    app.root().add_command("run", "run").on_run([] {});
    EXPECT_EQ(run_app(app, {"run"}), 0);
}

} // namespace test
