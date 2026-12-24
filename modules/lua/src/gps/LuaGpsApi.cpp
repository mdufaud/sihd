#include <string>

// clang-format off
#include <sihd/lua/gps/LuaGpsApi.hpp>
#include <sihd/lua/util/LuaUtilApi.hpp>
#include <sihd/lua/checked.hpp>
#include <luabridge3/LuaBridge/Vector.h>
// clang-format on

#include <sihd/core/Device.hpp>
#include <sihd/gps/DevGpsd.hpp>
#include <sihd/gps/DevLocator.hpp>
#include <sihd/gps/DevNmea.hpp>
#include <sihd/gps/NmeaTracker.hpp>
#include <sihd/gps/nmea.hpp>
#include <sihd/util/Node.hpp>
#include <sihd/util/SmartNodePtr.hpp>

namespace sihd::lua
{

using namespace sihd::gps;
using sihd::core::Device;
using namespace sihd::util;

namespace
{

luabridge::Namespace gps_namespace(lua_State *state)
{
    return luabridge::getGlobalNamespace(state).beginNamespace("sihd").beginNamespace("gps");
}

void bind_fix(lua_State *state)
{
    gps_namespace(state)
        .beginClass<Fix>("Fix")
        .addConstructor<void (*)()>()
        .addProperty("utc", &Fix::utc)
        .addProperty("latitude", &Fix::latitude)
        .addProperty("longitude", &Fix::longitude)
        .addProperty("altitude", &Fix::altitude)
        .addProperty("speed", &Fix::speed)
        .addProperty("course", &Fix::course)
        .addProperty("pdop", &Fix::pdop)
        .addProperty("hdop", &Fix::hdop)
        .addProperty("vdop", &Fix::vdop)
        .addProperty("satellites_used", &Fix::satellites_used)
        .addProperty("satellites_in_view", &Fix::satellites_in_view)
        .addProperty("mode", &Fix::mode)
        .endClass()
        // luabridge nests no class in a class: the Fix table hosts its enum like a namespace
        .beginNamespace("Fix")
        .beginNamespace("Mode")
        .addVariable("none", Fix::Mode::none)
        .addVariable("fix_2d", Fix::Mode::fix_2d)
        .addVariable("fix_3d", Fix::Mode::fix_3d)
        .endNamespace()
        .endNamespace();
}

void bind_nmea(lua_State *state)
{
    gps_namespace(state)
        .beginClass<Sentence>("Sentence")
        .addConstructor<void (*)()>()
        .addProperty("talker", &Sentence::talker)
        .addProperty("type", &Sentence::type)
        .addProperty("fields", &Sentence::fields)
        .endClass()
        .beginClass<Gga>("Gga")
        .addConstructor<void (*)()>()
        .addProperty("time", &Gga::time)
        .addProperty("latitude", &Gga::latitude)
        .addProperty("longitude", &Gga::longitude)
        .addProperty("quality", &Gga::quality)
        .addProperty("satellites_used", &Gga::satellites_used)
        .addProperty("hdop", &Gga::hdop)
        .addProperty("altitude", &Gga::altitude)
        .endClass()
        .beginClass<Rmc>("Rmc")
        .addConstructor<void (*)()>()
        .addProperty("time", &Rmc::time)
        .addProperty("valid", &Rmc::valid)
        .addProperty("latitude", &Rmc::latitude)
        .addProperty("longitude", &Rmc::longitude)
        .addProperty("speed", &Rmc::speed)
        .addProperty("course", &Rmc::course)
        .addProperty("date", &Rmc::date)
        .endClass()
        .beginClass<Gsa>("Gsa")
        .addConstructor<void (*)()>()
        .addProperty("mode", &Gsa::mode)
        .addProperty("satellites", &Gsa::satellites)
        .addProperty("pdop", &Gsa::pdop)
        .addProperty("hdop", &Gsa::hdop)
        .addProperty("vdop", &Gsa::vdop)
        .endClass()
        .beginClass<Gsv>("Gsv")
        .addConstructor<void (*)()>()
        .addProperty("message_count", &Gsv::message_count)
        .addProperty("message_number", &Gsv::message_number)
        .addProperty("satellites_in_view", &Gsv::satellites_in_view)
        .addProperty("satellites", &Gsv::satellites)
        .endClass()
        .beginNamespace("Gsv")
        .beginClass<Gsv::Satellite>("Satellite")
        .addConstructor<void (*)()>()
        .addProperty("id", &Gsv::Satellite::id)
        .addProperty("elevation", &Gsv::Satellite::elevation)
        .addProperty("azimuth", &Gsv::Satellite::azimuth)
        .addProperty("snr", &Gsv::Satellite::snr)
        .endClass()
        .endNamespace()
        .addFunction("parse_sentence", checked<&parse_sentence>)
        .addFunction("parse_gga", checked<&parse_gga>)
        .addFunction("parse_rmc", checked<&parse_rmc>)
        .addFunction("parse_gsa", checked<&parse_gsa>)
        .addFunction("parse_gsv", checked<&parse_gsv>)
        .beginClass<NmeaTracker>("NmeaTracker")
        .addConstructor<void (*)()>()
        .addFunction("feed", checked<+[](NmeaTracker *self, const std::string & line) {
                         return self->feed(line);
                     }>)
        .addFunction(
            "fix",
            +[](const NmeaTracker *self) -> Fix { return self->fix(); })
        .addFunction("reset", &NmeaTracker::reset)
        .endClass();
}

// derive from core Device and net DevTcpClient: core and net must be loaded first
void bind_devices(lua_State *state)
{
    gps_namespace(state)
        .deriveClass<DevNmea, Device>("DevNmea")
        .addConstructorFrom<SmartNodePtr<DevNmea>, void(const std::string &, Node *)>()
        .addFunction("set_buffer_capacity", &DevNmea::set_buffer_capacity)
        .endClass()
        .deriveClass<DevGpsd, sihd::net::DevTcpClient>("DevGpsd")
        .addConstructorFrom<SmartNodePtr<DevGpsd>, void(const std::string &, Node *)>()
        // throws while running: checked turns it into a sihd.Error
        .addFunction("set_device", checked<+[](DevGpsd *self, const std::string & path) -> Result<bool> {
                         return self->set_device(path);
                     }>)
        .endClass()
        .deriveClass<DevLocator, Device>("DevLocator")
        .addConstructorFrom<SmartNodePtr<DevLocator>, void(const std::string &, Node *)>()
        .addFunction("set_report_interval", checked<+[](DevLocator *self, int milliseconds) -> Result<bool> {
                         return self->set_report_interval(milliseconds);
                     }>)
        .addFunction("set_high_accuracy", checked<+[](DevLocator *self, bool active) -> Result<bool> {
                         return self->set_high_accuracy(active);
                     }>)
        .endClass();

    LuaUtilApi::declare_node_classes<DevNmea, DevGpsd, DevLocator>(state);
}

} // namespace

void LuaGpsApi::load_all(Vm & vm)
{
    LuaGpsApi::load_base(vm);
}

void LuaGpsApi::load_base(Vm & vm)
{
    bind_fix(vm.lua_state());
    bind_nmea(vm.lua_state());
    bind_devices(vm.lua_state());
}

} // namespace sihd::lua
