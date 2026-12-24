#include <stdexcept>
#include <string>

// clang-format off
#include <sihd/lua/net/LuaNetApi.hpp>
#include <sihd/lua/util/LuaUtilApi.hpp>
#include <sihd/lua/checked.hpp>
// clang-format on

#include <sihd/core/Device.hpp>
#include <sihd/net/ClientFrame.hpp>
#include <sihd/net/DevTcpClient.hpp>
#include <sihd/net/DevTcpServer.hpp>
#include <sihd/net/DevUdpReceiver.hpp>
#include <sihd/net/DevUdpSender.hpp>
#include <sihd/net/IpAddr.hpp>
#include <sihd/net/NetInterface.hpp>
#include <sihd/net/NetMonitor.hpp>
#include <sihd/net/dns.hpp>
#include <sihd/net/route.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Node.hpp>
#include <sihd/util/SmartNodePtr.hpp>

namespace sihd::lua
{

using namespace sihd::net;
using sihd::core::Device;
using namespace sihd::util;

SIHD_LOGGER;

namespace
{

class LuaNetMonitor
{
    public:
        Result<void> open() { return _monitor.open(); }
        bool is_open() const { return _monitor.is_open(); }
        void set_run_timeout(luabridge::LuaRef timeout) { _monitor.set_run_timeout(to_duration(timeout)); }
        bool run(lua_State *state)
        {
            LuaGilRelease release(state);
            return _monitor.run();
        }
        std::vector<NetMonitorEvent> events() const { return _monitor.events(); }

    private:
        NetMonitor _monitor;
};

// lua may collect the array a frame points into: the bound frame owns a copy of its payload
class LuaClientFrame
{
    public:
        LuaClientFrame() = default;

        LuaClientFrame(uint64_t client_id, ArrCharView payload): _client_id(client_id)
        {
            if (!_payload.from(payload.data(), payload.size()))
                throw std::runtime_error("ClientFrame: could not copy the payload");
        }

        Result<void> decode(const IArray *frame)
        {
            if (frame == nullptr)
                return std::unexpected(Error(ErrorCode::invalid_argument, "decode: expected an array"));
            ClientFrame decoded;
            auto done = decoded.decode(ArrByteView(*frame));
            SIHD_UNEXPECTED_RETURN(done);
            ArrChar payload;
            if (!payload.from(decoded.payload().data(), decoded.payload().size()))
                return std::unexpected(Error(ErrorCode::out_of_memory, "ClientFrame: could not copy the payload"));
            _client_id = decoded.client_id();
            _payload = std::move(payload);
            return {};
        }

        ArrByte encode() const { return ClientFrame(_client_id, _payload).encode(); }
        uint64_t client_id() const { return _client_id; }
        ArrChar payload() const { return _payload; }

    private:
        uint64_t _client_id = 0;
        ArrChar _payload;
};

} // namespace

void LuaNetApi::load_all(Vm & vm)
{
    LuaNetApi::load_base(vm);
}

void LuaNetApi::load_base(Vm & vm)
{
    luabridge::getGlobalNamespace(vm.lua_state())
        .beginNamespace("sihd")
        .beginNamespace("net")
        .beginClass<IpAddr>("IpAddr")
        .addConstructor<void (*)()>()
        .addFunction(
            "set_hostname",
            +[](IpAddr *self, const std::string & hostname) { self->set_hostname(hostname); })
        .addFunction("empty", &IpAddr::empty)
        .addFunction("has_ip", &IpAddr::has_ip)
        .addFunction("is_ipv4", &IpAddr::is_ipv4)
        .addFunction("is_ipv6", &IpAddr::is_ipv6)
        .addFunction("port", &IpAddr::port)
        .addFunction("fetch_hostname", checked<+[](lua_State *state, IpAddr *self) {
                         LuaGilRelease release(state);
                         return self->fetch_hostname();
                     }>)
        .addFunction(
            "hostname",
            +[](IpAddr *self) -> std::string { return self->hostname(); })
        .addFunction("str", &IpAddr::str)
        .addFunction("set_subnet_mask", checked<+[](IpAddr *self, const std::string & mask) {
                         return self->set_subnet_mask(mask);
                     }>)
        .addFunction("has_subnet", &IpAddr::has_subnet)
        .addFunction("subnet_value", &IpAddr::subnet_value)
        .addFunction("dump_subnet", &IpAddr::dump_subnet)
        .addFunction(
            "is_same_subnet",
            +[](IpAddr *self, const IpAddr & other) -> bool { return self->is_same_subnet(other); })
        .endClass()
        .addFunction(
            "ip_addr",
            +[](const std::string & host, luabridge::LuaRef port) -> IpAddr {
                if (port.isNil())
                    return IpAddr(host);
                return IpAddr(host, static_cast<int>(port));
            })
        .beginClass<NetInterface::Address>("NetInterfaceAddress")
        .addProperty("addr", &NetInterface::Address::addr)
        .addProperty("netmask", &NetInterface::Address::netmask)
        .addProperty("extra_addr", &NetInterface::Address::extra_addr)
        .endClass()
        .beginClass<NetInterface>("NetInterface")
        .addStaticProperty("Kind",
                           [](lua_State *state) {
                               luabridge::LuaRef kinds = luabridge::newTable(state);
                               kinds["unknown"] = NetInterface::Kind::unknown;
                               kinds["loopback"] = NetInterface::Kind::loopback;
                               kinds["ethernet"] = NetInterface::Kind::ethernet;
                               kinds["wifi"] = NetInterface::Kind::wifi;
                               kinds["cellular"] = NetInterface::Kind::cellular;
                               kinds["tunnel"] = NetInterface::Kind::tunnel;
                               kinds["ppp"] = NetInterface::Kind::ppp;
                               kinds["bridge"] = NetInterface::Kind::bridge;
                               return kinds;
                           })
        .addStaticFunction("get_all_interfaces", checked<+[](lua_State *state) {
                               LuaGilRelease release(state);
                               return NetInterface::get_all_interfaces();
                           }>)
        .addStaticFunction(
            "kind_str",
            +[](NetInterface::Kind kind) { return std::string(NetInterface::kind_str(kind)); })
        .addFunction(
            "name",
            +[](const NetInterface *self) { return self->name(); })
        .addFunction(
            "mac_addr",
            +[](const NetInterface *self) { return self->mac_addr(); })
        .addFunction("index", &NetInterface::index)
        .addFunction("kind", &NetInterface::kind)
        .addFunction("hardware", &NetInterface::hardware)
        .addFunction("mtu", &NetInterface::mtu)
        .addFunction("link_speed_bps", &NetInterface::link_speed_bps)
        .addFunction(
            "addresses",
            +[](const NetInterface *self) { return self->addresses(); })
        .addFunction(
            "addr4",
            +[](const NetInterface *self) { return self->addr4(); })
        .addFunction(
            "netmask4",
            +[](const NetInterface *self) { return self->netmask4(); })
        .addFunction(
            "extra_addr4",
            +[](const NetInterface *self) { return self->extra_addr4(); })
        .addFunction(
            "addr6",
            +[](const NetInterface *self) { return self->addr6(); })
        .addFunction(
            "netmask6",
            +[](const NetInterface *self) { return self->netmask6(); })
        .addFunction(
            "extra_addr6",
            +[](const NetInterface *self) { return self->extra_addr6(); })
        .addFunction("up", &NetInterface::up)
        .addFunction("broadcast", &NetInterface::broadcast)
        .addFunction("loopback", &NetInterface::loopback)
        .addFunction("point2point", &NetInterface::point2point)
        .addFunction("running", &NetInterface::running)
        .addFunction("noarp", &NetInterface::noarp)
        .addFunction("promisc", &NetInterface::promisc)
        .addFunction("notrailers", &NetInterface::notrailers)
        .addFunction("master", &NetInterface::master)
        .addFunction("slave", &NetInterface::slave)
        .addFunction("all_multicast", &NetInterface::all_multicast)
        .addFunction("supports_multicast", &NetInterface::supports_multicast)
        .endClass()
        .beginNamespace("route")
        .beginClass<route::Route>("Route")
        .addProperty("interface_name", &route::Route::interface_name)
        .addProperty("gateway", &route::Route::gateway)
        .addProperty("source", &route::Route::source)
        .addProperty("metric", &route::Route::metric)
        .endClass()
        .addFunction("find", checked<+[](lua_State *state, const IpAddr & destination) {
                         LuaGilRelease release(state);
                         return route::find(destination);
                     }>)
        .addFunction("defaults_ipv4", checked<+[](lua_State *state) {
                         LuaGilRelease release(state);
                         return route::defaults_ipv4();
                     }>)
        .addFunction("defaults_ipv6", checked<+[](lua_State *state) {
                         LuaGilRelease release(state);
                         return route::defaults_ipv6();
                     }>)
        .endNamespace()
        .beginNamespace("dns")
        .beginClass<dns::DnsServer>("DnsServer")
        .addProperty("addr", &dns::DnsServer::addr)
        .addProperty("interface_name", &dns::DnsServer::interface_name)
        .endClass()
        .addFunction("servers", checked<+[](lua_State *state, luabridge::LuaRef resolver_timeout) {
                         const Duration timeout = resolver_timeout.isNil() ? dns::default_resolver_timeout
                                                                           : to_duration(resolver_timeout);
                         LuaGilRelease release(state);
                         return dns::servers(timeout);
                     }>)
        .endNamespace()
        .beginClass<LuaClientFrame>("ClientFrame")
        .addConstructor<void (*)()>()
        .addStaticProperty(
            "header_size",
            +[] { return ClientFrame::header_size; })
        .addStaticFunction(
            "new",
            +[](uint64_t client_id, const IArray *payload) { return LuaClientFrame(client_id, ArrCharView(*payload)); })
        .addFunction("decode", checked<+[](LuaClientFrame *self, const IArray *frame) {
                         return self->decode(frame);
                     }>)
        .addFunction("encode", &LuaClientFrame::encode)
        .addFunction("client_id", &LuaClientFrame::client_id)
        .addFunction("payload", &LuaClientFrame::payload)
        .endClass()
        .beginNamespace("NetMonitorEventType")
        .addVariable("unknown", NetMonitorEventType::unknown)
        .addVariable("link", NetMonitorEventType::link)
        .addVariable("address", NetMonitorEventType::address)
        .addVariable("route", NetMonitorEventType::route)
        .addVariable("overflow", NetMonitorEventType::overflow)
        .endNamespace()
        .beginClass<NetMonitorEvent>("NetMonitorEvent")
        .addConstructor<void (*)()>()
        .addProperty("type", &NetMonitorEvent::type)
        .addProperty("removed", &NetMonitorEvent::removed)
        .addProperty("interface_name", &NetMonitorEvent::interface_name)
        .addProperty("address", &NetMonitorEvent::address)
        .addFunction("type_str", &NetMonitorEvent::type_str)
        .endClass()
        .beginClass<LuaNetMonitor>("NetMonitor")
        .addConstructor<void (*)()>()
        .addFunction("open", checked<+[](LuaNetMonitor *self) {
                         return self->open();
                     }>)
        .addFunction("is_open", &LuaNetMonitor::is_open)
        .addFunction("set_run_timeout", &LuaNetMonitor::set_run_timeout)
        .addFunction("run", &LuaNetMonitor::run)
        .addFunction("events", &LuaNetMonitor::events)
        .endClass()
        // devices (derive from core Device: core must be loaded first)
        .deriveClass<DevTcpClient, Device>("DevTcpClient")
        .addConstructorFrom<SmartNodePtr<DevTcpClient>, void(const std::string &, Node *)>()
        .addFunction("set_host", &DevTcpClient::set_host)
        .addFunction("set_port", &DevTcpClient::set_port)
        .addFunction("set_unix_path", &DevTcpClient::set_unix_path)
        .addFunction("set_buffer_capacity", &DevTcpClient::set_buffer_capacity)
        .addFunction("set_poll_timeout", &DevTcpClient::set_poll_timeout)
        .addFunction("set_connect_timeout", &DevTcpClient::set_connect_timeout)
        .addFunction("set_reconnect_interval", &DevTcpClient::set_reconnect_interval)
        .endClass()
        .deriveClass<DevTcpServer, Device>("DevTcpServer")
        .addConstructorFrom<SmartNodePtr<DevTcpServer>, void(const std::string &, Node *)>()
        .addFunction("set_host", &DevTcpServer::set_host)
        .addFunction("set_port", &DevTcpServer::set_port)
        .addFunction("set_unix_path", &DevTcpServer::set_unix_path)
        .addFunction("set_buffer_capacity", &DevTcpServer::set_buffer_capacity)
        .addFunction("set_poll_timeout", &DevTcpServer::set_poll_timeout)
        .addFunction("set_poll_limit", &DevTcpServer::set_poll_limit)
        .addFunction("set_queue_size", &DevTcpServer::set_queue_size)
        .addFunction("set_max_clients", &DevTcpServer::set_max_clients)
        .endClass()
        .deriveClass<DevUdpSender, Device>("DevUdpSender")
        .addConstructorFrom<SmartNodePtr<DevUdpSender>, void(const std::string &, Node *)>()
        .addFunction("set_host", &DevUdpSender::set_host)
        .addFunction("set_port", &DevUdpSender::set_port)
        .addFunction("set_unix_path", &DevUdpSender::set_unix_path)
        .endClass()
        .deriveClass<DevUdpReceiver, Device>("DevUdpReceiver")
        .addConstructorFrom<SmartNodePtr<DevUdpReceiver>, void(const std::string &, Node *)>()
        .addFunction("set_host", &DevUdpReceiver::set_host)
        .addFunction("set_port", &DevUdpReceiver::set_port)
        .addFunction("set_buffer_capacity", &DevUdpReceiver::set_buffer_capacity)
        .addFunction("set_poll_timeout", &DevUdpReceiver::set_poll_timeout)
        .endClass()
        .endNamespace()
        .endNamespace();

    LuaUtilApi::declare_node_classes<DevTcpClient, DevTcpServer, DevUdpSender, DevUdpReceiver>(vm.lua_state());
}

} // namespace sihd::lua
