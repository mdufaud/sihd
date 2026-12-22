#include <algorithm>
#include <array>
#include <csignal>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include <sihd/sys/App.hpp>
#include <sihd/sys/PluginLoader.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/signal.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/str.hpp>

namespace sihd::sys
{

using namespace sihd::util;

SIHD_LOGGER;

namespace
{

struct SigName
{
        std::string_view name;
        int sig;
};

constexpr auto sig_names = std::to_array<SigName>({
    {"INT", SIGINT},
    {"TERM", SIGTERM},
    {"ABRT", SIGABRT},
#if defined(SIGALRM)
    {"ALRM", SIGALRM},
#endif
#if defined(SIGHUP)
    {"HUP", SIGHUP},
#endif
#if defined(SIGQUIT)
    {"QUIT", SIGQUIT},
#endif
#if defined(SIGUSR1)
    {"USR1", SIGUSR1},
#endif
#if defined(SIGUSR2)
    {"USR2", SIGUSR2},
#endif
#if defined(SIGPIPE)
    {"PIPE", SIGPIPE},
#endif
});

std::optional<int> sig_from_conf_value(const std::string & name)
{
    std::string upper = name;
    str::to_upper(upper);
    std::string_view stripped = upper;
    if (stripped.starts_with("SIG"))
        stripped.remove_prefix(3);
    for (const SigName & entry : sig_names)
    {
        if (entry.name == stripped)
            return entry.sig;
    }
    return std::nullopt;
}

bool check_conf_keys(const sihd::json::Json & object,
                     std::initializer_list<std::string_view> keys,
                     std::string_view section)
{
    for (auto it = object.begin(); it != object.end(); ++it)
    {
        if (std::find(keys.begin(), keys.end(), std::string_view(it.key())) == keys.end())
        {
            SIHD_LOG(error, "App: unknown conf key '{}.{}'", section, it.key());
            return false;
        }
    }
    return true;
}

} // namespace

App::App(const Options & options): CliApp(options), _daemon("daemon")
{
    this->_set_default_signal_actions();
    this->root().bind("conf", _conf_path, "Configuration file path");
    this->set_conf_loader([this]() { return this->_read_conf(); });
}

App::~App()
{
    for (int sig = 1; sig < signal::max_signal; ++sig)
    {
        if (_sig_actions[sig].installed)
            (void)signal::unhandle(sig);
    }
    this->uninstall_logging();
}

void App::on_signal(std::function<void(int)> fn)
{
    _on_signal = std::move(fn);
}

ALogger *App::create_logger_sink(const std::string & plugin,
                                 const std::string & type,
                                 const std::string & name,
                                 Node *parent)
{
    if (plugin.empty() == false)
    {
        auto created = PluginLoader::create_from_library(plugin, type, name, parent);
        if (SIHD_UNEXPECTED_LOG(created))
            return nullptr;
        ALogger *sink = dynamic_cast<ALogger *>(created.value());
        if (sink == nullptr)
        {
            SIHD_LOG(error, "App: plugin '{}' factory did not create a logger sink", plugin);
            this->sinks().remove_child(created.value());
        }

        return sink;
    }
    auto linked = PluginLoader::create_from_linked(type, name, parent);
    if (SIHD_UNEXPECTED_LOG(linked))
        return nullptr;
    ALogger *sink = dynamic_cast<ALogger *>(linked.value());
    if (sink == nullptr)
    {
        SIHD_LOG(error, "App: factory of '{}' did not create a logger sink", type);
        this->sinks().remove_child(linked.value());
        return nullptr;
    }
    return sink;
}

bool App::apply_sihd_conf(const sihd::json::Json & conf)
{
    // a refused conf keeps the signal policy its installed handlers serve
    const auto previous_actions = _sig_actions;
    const bool applied = this->_apply_sihd_conf(conf);
    if (!applied)
        _sig_actions = previous_actions;
    return applied;
}

bool App::_apply_sihd_conf(const sihd::json::Json & conf)
{
    // each conf application recomputes the whole signal policy from the defaults
    this->_set_default_signal_actions();
    if (CliApp::apply_sihd_conf(conf) == false)
        return false;
    if (conf.is_object() == false)
        return true;
    if (conf.contains("signals"))
    {
        const sihd::json::Json signals = conf["signals"];

        if (signals.is_object() == false)
        {
            SIHD_LOG(error, "App: conf 'signals' must be an object");
            return false;
        }
        if (check_conf_keys(signals, {"stop", "ignore", "reload", "callback"}, "signals") == false)
            return false;
        constexpr std::pair<std::string_view, SigAction> conf_actions[] = {
            {"stop", SigAction::stop},
            {"ignore", SigAction::ignore},
            {"reload", SigAction::reload},
            {"callback", SigAction::callback},
        };
        for (const auto & [name, action] : conf_actions)
        {
            if (signals.contains(name) && this->_signal_actions_from_json(signals[name], action) == false)
                return false;
        }
    }

    if (conf.contains("daemon"))
    {
        const sihd::json::Json daemon = conf["daemon"];
        if (daemon.is_object() == false)
        {
            SIHD_LOG(error, "App: conf 'daemon' must be an object");
            return false;
        }
        if (check_conf_keys(daemon, {"user", "group", "pid_file", "working_dir", "umask", "run"}, "daemon") == false)
            return false;
        for (const std::string_view key : {"user", "group", "pid_file", "working_dir", "umask"})
        {
            if (daemon.contains(key) && daemon[key].is_string() == false)
            {
                SIHD_LOG(error, "App: conf 'daemon.{}' must be a string", key);

                return false;
            }
        }
        if (daemon.contains("run") && daemon["run"].is_bool() == false)
        {
            SIHD_LOG(error, "App: conf 'daemon.run' must be a boolean");
            return false;
        }

        // a requested privilege drop that cannot happen must stop the app, never leave it running as root
        std::optional<user::UserId> user_id;
        std::optional<user::GroupId> group_id;
        if (daemon.contains("user"))
        {
            const std::string user_name = daemon["user"].get_or<std::string>("");
            user_id = user::user_id_of(user_name);
            if (!user_id)
            {
                SIHD_LOG(error, "App: conf 'daemon.user' names an unknown user '{}'", user_name);
                return false;
            }
        }
        if (daemon.contains("group"))
        {
            const std::string group_name = daemon["group"].get_or<std::string>("");
            group_id = user::group_id_of(group_name);
            if (!group_id)
            {
                SIHD_LOG(error, "App: conf 'daemon.group' names an unknown group '{}'", group_name);
                return false;
            }
        }

        // both resolved before either is set: a refused one leaves the daemon as it was
        if (group_id && !_daemon.set_group(*group_id))
            return false;
        if (user_id && !_daemon.set_user(*user_id))
            return false;

        if (daemon.contains("umask") && !_daemon.set_umask(daemon["umask"].get_or<std::string>("")))
            return false;
        if (daemon.contains("pid_file"))
            _daemon.set_pid_file_path(daemon["pid_file"].get_or<std::string>(""));
        if (daemon.contains("working_dir"))
            _daemon.set_working_dir_path(daemon["working_dir"].get_or<std::string>(""));
        // daemonizing is explicit: the other keys only configure
        if (daemon.contains("run"))
            _daemon_run = daemon["run"].get_or<bool>(false);
    }
    return true;
}

int App::on_conf_loaded()
{
    if (_daemon_run)
    {
        if constexpr (Daemon::supported)
        {
            // never returns in the parent process
            if (_daemon.run() == false)
                return EXIT_FAILURE;
        }
        else
        {
            SIHD_LOG(warning, "App: daemonization is not supported on this platform");
        }
    }
    this->_install_signals();
    return 0;
}

void App::on_conf_reloaded()
{
    // the reload may add, remove or change signal actions: handlers must follow
    this->_install_signals();
}

void App::poll_events()
{
    // copied under the lock: a reload from another thread may rework the signal policy
    std::array<SignalState, signal::max_signal> actions;
    {
        std::lock_guard<std::recursive_mutex> lock(this->mutex());
        actions = _sig_actions;
    }
    for (int sig = 1; sig < signal::max_signal; ++sig)
    {
        const SigAction action = actions[sig].action;
        if (action == SigAction::none)
            continue;
        std::optional<signal::SigStatus> status = signal::status(sig);
        if (status.has_value() == false || status->received.load() == 0)
            continue;
        signal::reset_received(sig);
        switch (action)
        {
            case SigAction::stop:
                SIHD_LOG(info, "App: {} received, stopping", signal::name(sig));
                this->stop();
                break;
            case SigAction::none:
                break;
            case SigAction::ignore:
                break;
            case SigAction::reload:
                this->reload();
                break;
            case SigAction::callback:
                if (_on_signal)
                    _on_signal(sig);
                break;
        }
    }
}

void App::_set_default_signal_actions()
{
    for (SignalState & state : _sig_actions)
        state.action = SigAction::none;
    _sig_actions[SIGINT].action = SigAction::stop;
    _sig_actions[SIGTERM].action = SigAction::stop;
}

bool App::_set_signal_action(int64_t sig, SigAction action)
{
    if (sig < 1 || sig >= signal::max_signal)
    {
        SIHD_LOG(error, "App: signal {} out of range", sig);
        return false;
    }
    _sig_actions[sig].action = action;
    return true;
}

bool App::_signal_action_from_entry(const sihd::json::Json & entry, SigAction action)
{
    if (entry.is_number_integer() || entry.is_number_unsigned())
        return this->_set_signal_action(entry.get<int64_t>(), action);
    std::optional<int> sig = sig_from_conf_value(entry.get_or<std::string>(""));
    if (sig.has_value() == false)
    {
        SIHD_LOG(error, "App: unknown signal in conf '{}'", entry.get_or<std::string>(""));
        return false;
    }
    return this->_set_signal_action(*sig, action);
}

bool App::_signal_actions_from_json(const sihd::json::Json & json, SigAction action)
{
    if (json.is_array())
    {
        for (auto it = json.begin(); it != json.end(); ++it)
        {
            if (this->_signal_action_from_entry(it.value(), action) == false)
                return false;
        }
        return true;
    }
    return this->_signal_action_from_entry(json, action);
}

void App::_install_signals()
{
    for (int sig = 1; sig < signal::max_signal; ++sig)
    {
        SignalState & state = _sig_actions[sig];
        if (state.action == SigAction::none)
        {
            if (state.installed && !SIHD_UNEXPECTED_LOG(signal::unhandle(sig)))
                state.installed = false;
            continue;
        }
        auto installed = state.action == SigAction::ignore ? signal::ignore(sig) : signal::handle(sig);
        if (SIHD_UNEXPECTED_LOG(installed))
            continue;
        state.installed = true;
    }
}

std::string App::_read_conf()
{
    if (_conf_path.empty())
        return "";
    auto content = fs::read_all(_conf_path);
    if (content.has_value() == false)
        throw std::runtime_error("cannot read conf file '" + _conf_path + "'");
    return *content;
}

} // namespace sihd::sys
