#include <sihd/util/build.hpp>

#if defined(__SIHD_LINUX__)

# include <algorithm>
# include <optional>

# include <fmt/format.h>

# include "../internal/desktop_bus.hpp"
# include "Impl.hpp"

namespace sihd::sys::linux_::dbus
{

using enum sihd::util::ErrorCode;
using namespace sihd::util;

namespace
{

constexpr ZStringView bus_driver = "org.freedesktop.DBus";

# if !defined(__SIHD_ANDROID__) && !defined(__SIHD_EMSCRIPTEN__)

using MatchFunction = void (*)(::DBusConnection *, const char *, ::DBusError *);

Result<void> apply_match(::DBusConnection *connection, ZStringView rule, MatchFunction function)
{
    ::DBusError dbus_error;
    dbus_error_init(&dbus_error);
    function(connection, rule.c_str(), &dbus_error);
    if (dbus_error_is_set(&dbus_error))
        return std::unexpected(dbus_error_take(dbus_error));
    return {};
}

// key: with its '=', "sender="
std::optional<std::string> value_of(std::string_view rule, std::string_view key)
{
    for (size_t pos = rule.find(key); pos != std::string_view::npos; pos = rule.find(key, pos + 1))
    {
        const size_t before = rule.find_last_not_of(' ', pos == 0 ? 0 : pos - 1);
        if (pos != 0 && before != std::string_view::npos && rule[before] != ',')
            continue;
        std::string_view value = rule.substr(pos + key.size());
        if (value.starts_with('\''))
            value.remove_prefix(1);
        return std::string(value.substr(0, value.find_first_of("',")));
    }
    return std::nullopt;
}

std::optional<std::string> sender_of(std::string_view rule)
{
    return value_of(rule, "sender=");
}

bool allows(std::string_view rule, std::string_view key, const char *value)
{
    const auto expected = value_of(rule, key);
    return !expected || *expected == string_or_empty(value);
}

// the bus checked the arguments of the rule: only what names the signal is compared
bool names_signal(std::string_view rule, ::DBusMessage *message)
{
    const std::string path = string_or_empty(dbus_message_get_path(message));
    const std::string root = value_of(rule, "path_namespace=").value_or("/");
    const bool is_in_namespace = root == "/" || path == root || path.starts_with(root + "/");
    return is_in_namespace && allows(rule, "type=", "signal") && allows(rule, "path=", path.c_str())
           && allows(rule, "interface=", dbus_message_get_interface(message))
           && allows(rule, "member=", dbus_message_get_member(message));
}

// a unique name and the bus driver own themselves
bool is_well_known(std::string_view name)
{
    return !name.starts_with(':') && name != bus_driver.view();
}

std::string owner_change_rule(std::string_view name)
{
    return fmt::format("{},arg0='{}'",
                       signal_rule(bus_driver.view(), "/org/freedesktop/DBus", bus_driver.view(), "NameOwnerChanged"),
                       name);
}

Result<std::string> owner_of(Connection & connection, const std::string & name)
{
    Message request;
    auto built = request.method_call(bus_driver, "/org/freedesktop/DBus", bus_driver, "GetNameOwner");
    SIHD_UNEXPECTED_RETURN(built);
    auto added = request.add(name);
    SIHD_UNEXPECTED_RETURN(added);
    auto reply = request.call(connection, internal::dbus_call_timeout);
    if (!reply.has_value() && has_error_name(reply.error(), "org.freedesktop.DBus.Error.NameHasNoOwner"))
        return std::string();
    SIHD_UNEXPECTED_RETURN(reply);
    return Iter(*reply).get<std::string>();
}

# endif

Result<void> read_credential(Credentials & credentials, const std::string & key, Iter & value)
{
    if (key == "UnixUserID")
    {
        auto uid = value.get<uint32_t>();
        SIHD_UNEXPECTED_RETURN(uid);
        credentials.user = user::UserId::from_native(*uid);
    }
    if (key == "ProcessID")
    {
        auto pid = value.get<uint32_t>();
        SIHD_UNEXPECTED_RETURN(pid);
        credentials.pid = static_cast<pid_t>(*pid);
    }
    if (key == "UnixGroupIDs")
    {
        auto gids = value.get_array<uint32_t>();
        SIHD_UNEXPECTED_RETURN(gids);
        for (const uint32_t gid : *gids)
            credentials.groups.emplace_back(user::GroupId::from_native(gid));
    }
    return {};
}

} // namespace

Connection::Connection() = default;

Connection::Connection(Connection && other) = default;

Connection & Connection::operator=(Connection && other) = default;

Connection::~Connection() = default;

bool Connection::is_open() const
{
    return _impl != nullptr;
}

void Connection::close()
{
    _impl.reset();
}

void Connection::disable_auto_start()
{
    _auto_start = false;
}

Result<Credentials> Connection::credentials(ZStringView bus_name, Duration timeout)
{
    Message request;
    auto built = request.method_call(bus_driver, "/org/freedesktop/DBus", bus_driver, "GetConnectionCredentials");
    SIHD_UNEXPECTED_RETURN(built);
    auto name_added = request.add(bus_name);
    SIHD_UNEXPECTED_RETURN(name_added);
    auto reply = request.call(*this, timeout);
    SIHD_UNEXPECTED_RETURN(reply);

    auto entries = Iter(*reply).entries<std::string>();
    SIHD_UNEXPECTED_RETURN(entries);
    Credentials credentials;
    for (auto & [key, value] : *entries)
    {
        auto read = read_credential(credentials, key, value);
        SIHD_UNEXPECTED_RETURN(read);
    }
    return credentials;
}

# if !defined(__SIHD_ANDROID__) && !defined(__SIHD_EMSCRIPTEN__)

Connection::Impl::~Impl()
{
    if (connection == nullptr)
        return;
    dbus_connection_close(connection);
    dbus_connection_unref(connection);
}

Result<void> Connection::Impl::adopt(::DBusConnection *opened, ::DBusError & dbus_error)
{
    if (opened == nullptr)
        return std::unexpected(dbus_error_take(dbus_error));
    // libdbus calls _exit() on a lost bus otherwise
    dbus_connection_set_exit_on_disconnect(opened, FALSE);
    connection = opened;

    int fd = -1;
    if (!dbus_connection_get_unix_fd(connection, &fd))
        return std::unexpected(Error(io_error, "dbus connection has no unix socket"));
    auto wake_opened = wake.open();
    SIHD_UNEXPECTED_RETURN(wake_opened);
    auto queued_opened = queued.open();
    SIHD_UNEXPECTED_RETURN(queued_opened);
    poll.set_read_fd(fd);
    poll.set_read_fd(wake.fd());
    poll.set_read_fd(queued.fd());
    return {};
}

Result<void> Connection::open(Bus bus)
{
    ::DBusError dbus_error;
    dbus_error_init(&dbus_error);
    auto impl = std::make_unique<Impl>();
    auto adopted = impl->adopt(
        dbus_bus_get_private(bus == Bus::system ? DBUS_BUS_SYSTEM : DBUS_BUS_SESSION, &dbus_error),
        dbus_error);
    SIHD_UNEXPECTED_RETURN(adopted);
    _impl = std::move(impl);
    return {};
}

Result<void> Connection::open(ZStringView address)
{
    ::DBusError dbus_error;
    dbus_error_init(&dbus_error);
    auto impl = std::make_unique<Impl>();
    auto adopted = impl->adopt(dbus_connection_open_private(address.c_str(), &dbus_error), dbus_error);
    SIHD_UNEXPECTED_RETURN(adopted);
    if (!dbus_bus_register(impl->connection, &dbus_error))
        return std::unexpected(dbus_error_take(dbus_error));
    _impl = std::move(impl);
    return {};
}

Result<void> Connection::_check_name(ZStringView name) const
{
    if (_impl == nullptr)
        return std::unexpected(connection_not_open());
    if (!dbus_validate_bus_name(name.c_str(), nullptr))
        return std::unexpected(Error(invalid_argument, "invalid dbus name: {}", name));
    return {};
}

Result<NameRequest> Connection::request_name(ZStringView name, const NameOptions & options)
{
    auto checked = this->_check_name(name);
    SIHD_UNEXPECTED_RETURN(checked);
    unsigned int flags = 0;
    if (options.allow_replacement)
        flags |= DBUS_NAME_FLAG_ALLOW_REPLACEMENT;
    if (options.replace_existing)
        flags |= DBUS_NAME_FLAG_REPLACE_EXISTING;
    if (!options.queue)
        flags |= DBUS_NAME_FLAG_DO_NOT_QUEUE;
    ::DBusError dbus_error;
    dbus_error_init(&dbus_error);
    const int reply = dbus_bus_request_name(_impl->connection, name.c_str(), flags, &dbus_error);
    if (dbus_error_is_set(&dbus_error))
        return std::unexpected(dbus_error_take(dbus_error));
    if (reply == DBUS_REQUEST_NAME_REPLY_IN_QUEUE)
        return NameRequest::queued;
    if (reply != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER && reply != DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER)
        return std::unexpected(Error(already_exists, "dbus name {} is owned by another connection", name));
    return NameRequest::primary_owner;
}

Result<void> Connection::release_name(ZStringView name)
{
    auto checked = this->_check_name(name);
    SIHD_UNEXPECTED_RETURN(checked);
    ::DBusError dbus_error;
    dbus_error_init(&dbus_error);
    const int reply = dbus_bus_release_name(_impl->connection, name.c_str(), &dbus_error);
    if (dbus_error_is_set(&dbus_error))
        return std::unexpected(dbus_error_take(dbus_error));
    if (reply == DBUS_RELEASE_NAME_REPLY_NON_EXISTENT)
        return std::unexpected(Error(not_found, "dbus name {} has no owner", name));
    if (reply == DBUS_RELEASE_NAME_REPLY_NOT_OWNER)
        return std::unexpected(Error(invalid_argument, "dbus name {} is owned by another connection", name));
    return {};
}

Result<bool> Connection::name_has_owner(ZStringView name)
{
    auto checked = this->_check_name(name);
    SIHD_UNEXPECTED_RETURN(checked);
    ::DBusError dbus_error;
    dbus_error_init(&dbus_error);
    const dbus_bool_t owned = dbus_bus_name_has_owner(_impl->connection, name.c_str(), &dbus_error);
    if (dbus_error_is_set(&dbus_error))
        return std::unexpected(dbus_error_take(dbus_error));
    return owned != 0;
}

bool Connection::Impl::accepts(::DBusMessage *message)
{
    if (dbus_message_get_type(message) != DBUS_MESSAGE_TYPE_SIGNAL)
        return true;
    const std::string sender = string_or_empty(dbus_message_get_sender(message));
    const bool is_wanted = rules.empty() || std::ranges::any_of(rules, [&](const std::string & rule) {
                               const std::string expected = sender_of(rule).value_or(sender);
                               const auto owner = owners.find(expected);
                               return sender == (owner != owners.end() ? owner->second : expected)
                                      && names_signal(rule, message);
                           });
    if (sender != bus_driver.view())
        return is_wanted;
    const char *name = nullptr;
    const char *old_owner = nullptr;
    const char *new_owner = nullptr;
    if (!dbus_message_is_signal(message, bus_driver.c_str(), "NameOwnerChanged")
        || !dbus_message_get_args(message,
                                  nullptr,
                                  DBUS_TYPE_STRING,
                                  &name,
                                  DBUS_TYPE_STRING,
                                  &old_owner,
                                  DBUS_TYPE_STRING,
                                  &new_owner,
                                  DBUS_TYPE_INVALID))
        return true;
    const auto followed = owners.find(name);
    if (followed == owners.end())
        return true;
    followed->second = new_owner;
    // followed for the sender check only, unless a rule asks the bus driver
    return is_wanted;
}

Result<void> Connection::add_match(ZStringView rule)
{
    if (_impl == nullptr)
        return std::unexpected(connection_not_open());
    auto matched = apply_match(_impl->connection, rule, dbus_bus_add_match);
    SIHD_UNEXPECTED_RETURN(matched);

    const std::optional<std::string> sender = sender_of(rule);
    if (sender.has_value() && is_well_known(*sender) && !_impl->owners.contains(*sender))
    {
        // followed before asking: no change of owner falls between both
        const std::string owner_change = owner_change_rule(*sender);
        auto followed = apply_match(_impl->connection, owner_change, dbus_bus_add_match);
        auto owner = followed.and_then([this, &sender] { return owner_of(*this, *sender); });
        if (!owner.has_value())
        {
            (void)apply_match(_impl->connection, rule, dbus_bus_remove_match);
            if (followed.has_value())
                (void)apply_match(_impl->connection, owner_change, dbus_bus_remove_match);
        }
        SIHD_UNEXPECTED_RETURN(owner);
        _impl->owners.emplace(*sender, std::move(*owner));
    }
    _impl->rules.emplace_back(rule.view());
    return {};
}

Result<void> Connection::remove_match(ZStringView rule)
{
    if (_impl == nullptr)
        return std::unexpected(connection_not_open());
    auto removed = apply_match(_impl->connection, rule, dbus_bus_remove_match);
    SIHD_UNEXPECTED_RETURN(removed);

    const auto it = std::ranges::find(_impl->rules, rule.view());
    if (it == _impl->rules.end())
        return {};
    _impl->rules.erase(it);
    const std::optional<std::string> sender = sender_of(rule);
    if (!sender.has_value()
        || std::ranges::any_of(_impl->rules,
                               [&sender](const std::string & other) { return sender_of(other) == sender; })
        || _impl->owners.erase(*sender) == 0)
        return {};
    return apply_match(_impl->connection, owner_change_rule(*sender), dbus_bus_remove_match);
}

Result<void> Connection::interrupt()
{
    if (_impl == nullptr)
        return std::unexpected(connection_not_open());
    return _impl->wake.notify();
}

# else

Result<void> Connection::open(Bus)
{
    return unsupported_platform();
}

Result<void> Connection::open(ZStringView)
{
    return unsupported_platform();
}

Result<NameRequest> Connection::request_name(ZStringView, const NameOptions &)
{
    return unsupported_platform();
}

Result<void> Connection::release_name(ZStringView)
{
    return unsupported_platform();
}

Result<bool> Connection::name_has_owner(ZStringView)
{
    return unsupported_platform();
}

Result<void> Connection::add_match(ZStringView)
{
    return unsupported_platform();
}

Result<void> Connection::remove_match(ZStringView)
{
    return unsupported_platform();
}

Result<void> Connection::interrupt()
{
    return unsupported_platform();
}

# endif

} // namespace sihd::sys::linux_::dbus

#endif
