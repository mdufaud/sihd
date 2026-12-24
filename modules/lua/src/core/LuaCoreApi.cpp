#include <atomic>
#include <set>
#include <vector>

#include <sihd/core/ACoreObject.hpp>
#include <sihd/core/Channel.hpp>
#include <sihd/core/ChannelWaiter.hpp>
#include <sihd/core/Core.hpp>
#include <sihd/core/DevBatcher.hpp>
#include <sihd/core/DevFilter.hpp>
#include <sihd/core/DevMessage.hpp>
#include <sihd/core/DevPlayer.hpp>
#include <sihd/core/DevPulsation.hpp>
#include <sihd/core/DevRecorder.hpp>
#include <sihd/core/DevSampler.hpp>
#include <sihd/core/DevStats.hpp>
#include <sihd/core/DevWorker.hpp>
#include <sihd/core/DevWorkerPool.hpp>
#include <sihd/core/Device.hpp>
#include <sihd/lua/checked.hpp>
#include <sihd/lua/core/LuaCoreApi.hpp>
#include <sihd/lua/util/LuaUtilApi.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Node.hpp>
#include <sihd/util/SmartNodePtr.hpp>

namespace sihd::lua
{

SIHD_LOGGER;

using namespace sihd::util;
using namespace sihd::core;

namespace
{

std::mutex handler_map_mutex;
// never destroyed: channels may keep a pointer to their handler past the universe and the process exit
auto & handler_map = *new std::map<lua_State *, std::unique_ptr<LuaCoreApi::LuaChannelHandler>>;

class LuaChannelWaiter;
// taken without the lua lock: a waiter is cleared under it, which can wait for an observer wanting the lua lock
std::mutex waiters_mutex;
auto & waiters = *new std::set<LuaChannelWaiter *>;

// a waiter keeps its channel: the userdata is anchored in the registry while the waiter observes it
class LuaChannelWaiter: public ChannelWaiter
{
    public:
        LuaChannelWaiter(Channel *channel, lua_State *universe, const LuaGilRelease &):
            ChannelWaiter(channel),
            _universe(universe),
            _channel(universe)
        {
        }

        ~LuaChannelWaiter()
        {
            // collected by lua_close: no other thread may get the lua lock
            if (!_attached)
                return;
            LuaGilRelease release(_universe);
            {
                std::lock_guard lock(waiters_mutex);
                waiters.erase(this);
            }
            this->clear();
        }

        lua_State *universe() const { return _universe; }

        // under the lua lock, the channel userdata being at index of the stack
        void anchor(lua_State *state, int index)
        {
            lua_pushvalue(state, index);
            lua_xmove(state, _universe, 1);
            _channel = luabridge::LuaRef::fromStack(_universe);
        }

        void attach()
        {
            LuaGilRelease release(_universe);
            std::lock_guard lock(waiters_mutex);
            waiters.insert(this);
            _attached = true;
        }

        void drop_anchor() { _channel = luabridge::LuaRef(_universe); }

        // before lua_close: the channels it frees must have no observer left
        static void detach_all(lua_State *universe)
        {
            LuaGilRelease release(universe);
            // held until the end: a waiter another thread collects is still being cleared
            std::lock_guard lock(waiters_mutex);
            std::erase_if(waiters, [universe](LuaChannelWaiter *waiter) {
                if (waiter->universe() != universe)
                    return false;
                waiter->clear();
                waiter->_attached = false;
                return true;
            });
        }

    private:
        lua_State *_universe;
        luabridge::LuaRef _channel;
        std::atomic<bool> _attached = false;
};

// every C++ local dies in here: the factory raises from a frame that only holds the waiter pointer
int new_waiter(lua_State *state, LuaChannelWaiter *& waiter)
{
    auto channel = luabridge::Stack<Channel *>::get(state, 2);
    if (!channel || *channel == nullptr)
        return push_error(state, Error(ErrorCode::invalid_argument, "ChannelWaiter: expected a channel"));
    lua_State *universe = Vm::main_state(state);
    try
    {
        waiter = new LuaChannelWaiter(*channel, universe, LuaGilRelease(state));
    }
    catch (const std::exception & exception)
    {
        return push_error(state, error_from_exception(exception));
    }
    waiter->anchor(state, 2);
    waiter->attach();
    Vm::at_close(universe, &waiters, &LuaChannelWaiter::detach_all);
    return 0;
}

// the channel observers may be in another thread waiting for the lua lock
template <typename T>
bool write_released(Channel *self, size_t idx, T value, lua_State *state)
{
    LuaGilRelease release(state);
    return self->write<T>(idx, value);
}

} // namespace

LuaCoreApi::LuaChannelHandler *LuaCoreApi::get_handler(lua_State *state)
{
    // called from a coroutine by an observer
    lua_State *universe = Vm::main_state(state);
    std::lock_guard lock(handler_map_mutex);
    auto it = handler_map.find(universe);
    if (it != handler_map.end())
        return it->second.get();
    return nullptr;
}

void LuaCoreApi::unload(Vm & vm)
{
    LuaChannelHandler *handler = LuaCoreApi::get_handler(vm.lua_state());
    if (handler == nullptr)
        return;
    LuaGilGuard guard(vm.lua_state());
    handler->retire();
}

void LuaCoreApi::load(Vm & vm)
{
    lua_State *universe = Vm::main_state(vm.lua_state());
    {
        std::lock_guard lock(handler_map_mutex);
        std::unique_ptr<LuaChannelHandler> & handler = handler_map[universe];
        if (handler == nullptr)
            handler = std::make_unique<LuaChannelHandler>();
    }
    Vm::at_close(universe, &handler_map, [](lua_State *closing) {
        LuaChannelHandler *handler = LuaCoreApi::get_handler(closing);
        if (handler != nullptr)
            handler->retire();
    });

    luabridge::getGlobalNamespace(vm.lua_state())
        .beginNamespace("sihd")
        .beginNamespace("core")
        .deriveClass<Device, Node>("Device")
        .addFunction("set_conf", checked<&LuaUtilApi::configurable_set_conf<Device>>)
        .addFunction("find_channel", checked<+[](Device *self, const std::string & name) {
                         return self->find_channel(name);
                     }>)
        .addFunction("get_channel", checked<+[](Device *self, const std::string & name) {
                         return self->get_channel(name);
                     }>)
        .addFunction(
            "add_channel",
            static_cast<Channel *(Device::*)(const std::string &, std::string_view, size_t)>(&Device::add_channel))
        .addFunction("setup", &LuaUtilApi::released<&AService::setup, Device>)
        .addFunction("init", &LuaUtilApi::released<&AService::init, Device>)
        .addFunction("start", &LuaUtilApi::released<&AService::start, Device>)
        .addFunction("stop", &LuaUtilApi::released<&AService::stop, Device>)
        .addFunction("reset", &LuaUtilApi::released<&AService::reset, Device>)
        .addFunction("is_running", static_cast<bool (Device::*)() const>(&ACoreService::is_running))
        .addFunction("device_state", &LuaUtilApi::released<&Device::device_state, Device>)
        .addFunction("device_state_str", &LuaUtilApi::released<&Device::device_state_str, Device>)
        .addFunction(
            "service_ctrl",
            +[](Device *self) -> ServiceController * {
                // service_ctrl() is public on AService (protected override on Device)
                return dynamic_cast<ServiceController *>(static_cast<AService *>(self)->service_ctrl());
            })
        .endClass()
        .deriveClass<Core, Device>("Core")
        .addConstructorFrom<SmartNodePtr<Core>, void(const std::string &, Node *)>()
        .endClass()
        .deriveClass<Channel, Named>("Channel")
        .addConstructorFrom<SmartNodePtr<Channel>, void(const std::string &, const std::string &, size_t, Node *)>()
        .addFunction("set_write_on_change", &Channel::set_write_on_change)
        .addFunction("notify", &LuaUtilApi::released<&Channel::notify, Channel>)
        .addFunction("timestamp", &Channel::timestamp)
        .addFunction("size", &Channel::size)
        .addFunction("capacity", &Channel::capacity)
        .addFunction("reserve", &Channel::reserve)
        .addFunction("resize", &Channel::resize)
        .addFunction("array", static_cast<const IArray *(Channel::*)() const>(&Channel::array))
        .addFunction(
            "set_observer",
            checked<+[](Channel *self, luabridge::LuaRef fun, lua_State *state) -> Result<void> {
                LuaChannelHandler *handler = LuaCoreApi::get_handler(state);
                if (handler == nullptr)
                    return std::unexpected(Error(ErrorCode::not_initialized, "LuaCoreApi not loaded for this VM"));
                if (fun.isNil())
                {
                    handler->remove_channel_obs(self);
                    LuaGilRelease release(state);
                    self->remove_observer(handler);
                }
                else if (fun.isFunction())
                {
                    handler->add_channel_obs(self, state, fun);
                    LuaGilRelease release(state);
                    self->add_observer(handler);
                }
                else
                    return std::unexpected(
                        Error(ErrorCode::invalid_argument, "set_observer argument must be a function"));
                return {};
            }>)
        .addFunction(
            "copy_to",
            +[](Channel *self, IArray *array_ptr, lua_State *state) {
                LuaGilRelease release(state);
                return self->copy_to(*array_ptr);
            })
        .addFunction(
            "write_array",
            +[](Channel *self, const IArray *array_ptr, lua_State *state) {
                LuaGilRelease release(state);
                return array_ptr != nullptr ? self->write(*array_ptr) : false;
            })
        .addFunction(
            "write",
            +[](Channel *self, size_t idx, luabridge::LuaRef arg, lua_State *state) {
                if (self->array() == nullptr)
                    return false;
                switch (self->array()->data_type())
                {
                    case TYPE_BOOL:
                        return write_released<bool>(self, idx, static_cast<bool>(arg), state);
                    case TYPE_CHAR:
                        return write_released<char>(self, idx, static_cast<char>(arg), state);
                    case TYPE_BYTE:
                        return write_released<int8_t>(self, idx, static_cast<int8_t>(arg), state);
                    case TYPE_UBYTE:
                        return write_released<uint8_t>(self, idx, static_cast<uint8_t>(arg), state);
                    case TYPE_SHORT:
                        return write_released<int16_t>(self, idx, static_cast<int16_t>(arg), state);
                    case TYPE_USHORT:
                        return write_released<uint16_t>(self, idx, static_cast<uint16_t>(arg), state);
                    case TYPE_INT:
                        return write_released<int32_t>(self, idx, static_cast<int32_t>(arg), state);
                    case TYPE_UINT:
                        return write_released<uint32_t>(self, idx, static_cast<uint32_t>(arg), state);
                    case TYPE_LONG:
                        return write_released<int64_t>(self, idx, static_cast<int64_t>(arg), state);
                    case TYPE_ULONG:
                        return write_released<uint64_t>(self, idx, static_cast<uint64_t>(arg), state);
                    case TYPE_FLOAT:
                        return write_released<float>(self, idx, static_cast<float>(arg), state);
                    case TYPE_DOUBLE:
                        return write_released<double>(self, idx, static_cast<double>(arg), state);
                    default:
                        return false;
                }
            })
        .addFunction(
            "read",
            +[](Channel *self, size_t idx, lua_State *state) {
                luabridge::LuaRef ret(state);
                if (self->array() == nullptr)
                    return ret;
                switch (self->array()->data_type())
                {
                    case TYPE_BOOL:
                        ret = self->read<bool>(idx);
                        break;
                    case TYPE_CHAR:
                        ret = self->read<char>(idx);
                        break;
                    case TYPE_BYTE:
                        ret = self->read<int8_t>(idx);
                        break;
                    case TYPE_UBYTE:
                        ret = self->read<uint8_t>(idx);
                        break;
                    case TYPE_SHORT:
                        ret = self->read<int16_t>(idx);
                        break;
                    case TYPE_USHORT:
                        ret = self->read<uint16_t>(idx);
                        break;
                    case TYPE_INT:
                        ret = self->read<int32_t>(idx);
                        break;
                    case TYPE_UINT:
                        ret = self->read<uint32_t>(idx);
                        break;
                    case TYPE_LONG:
                        ret = self->read<int64_t>(idx);
                        break;
                    case TYPE_ULONG:
                        ret = self->read<uint64_t>(idx);
                        break;
                    case TYPE_FLOAT:
                        ret = self->read<float>(idx);
                        break;
                    case TYPE_DOUBLE:
                        ret = self->read<double>(idx);
                        break;
                    default:
                        break;
                }
                return ret;
            })
        .endClass()
        .deriveClass<ACoreObject, Named>("ACoreObject")
        .addFunction("set_conf", checked<&LuaUtilApi::configurable_set_conf<ACoreObject>>)
        .addFunction("setup", &LuaUtilApi::released<&AService::setup, ACoreObject>)
        .addFunction("init", &LuaUtilApi::released<&AService::init, ACoreObject>)
        .addFunction("start", &LuaUtilApi::released<&AService::start, ACoreObject>)
        .addFunction("stop", &LuaUtilApi::released<&AService::stop, ACoreObject>)
        .addFunction("reset", &LuaUtilApi::released<&AService::reset, ACoreObject>)
        .addFunction("is_running", static_cast<bool (ACoreObject::*)() const>(&ACoreService::is_running))
        .endClass()
        .beginClass<LuaChannelWaiter>("ChannelWaiter")
        .addFactory(
            +[](lua_State *L) -> LuaChannelWaiter * {
                LuaChannelWaiter *waiter = nullptr;
                if (new_waiter(L, waiter) < 0)
                    lua_error(L);
                return waiter;
            },
            +[](LuaChannelWaiter *waiter) { delete waiter; })
        .addFunction(
            "observe",
            +[](LuaChannelWaiter *self, Channel *channel, lua_State *state) {
                bool observed = false;
                {
                    LuaGilRelease release(state);
                    observed = self->observe(channel);
                }
                if (observed)
                    self->anchor(state, 2);
                return observed;
            })
        .addFunction(
            "clear",
            +[](LuaChannelWaiter *self, lua_State *state) {
                {
                    LuaGilRelease release(state);
                    self->clear();
                }
                self->drop_anchor();
            })
        .addFunction(
            "wait",
            +[](LuaChannelWaiter *self, uint32_t notifications, lua_State *state) {
                LuaGilRelease release(state);
                self->wait(notifications);
            })
        .addFunction(
            "wait_for",
            +[](LuaChannelWaiter *self, luabridge::LuaRef duration, uint32_t notifications, lua_State *state) {
                Duration dur = sihd::lua::to_duration(duration);
                LuaGilRelease release(state);
                return self->wait_for(dur, notifications);
            })
        // prev_* count notifications from the last wait instead of this call: use them when the same
        // thread writes then waits, else a notification landing before the wait is missed
        .addFunction(
            "prev_wait",
            +[](LuaChannelWaiter *self, uint32_t notifications, lua_State *state) {
                LuaGilRelease release(state);
                self->prev_wait(notifications);
            })
        .addFunction(
            "prev_wait_for",
            +[](LuaChannelWaiter *self, luabridge::LuaRef duration, uint32_t notifications, lua_State *state) {
                Duration dur = sihd::lua::to_duration(duration);
                LuaGilRelease release(state);
                return self->prev_wait_for(dur, notifications);
            })
        .addFunction(
            "observing",
            +[](LuaChannelWaiter *self) { return static_cast<Channel *>(self->observing()); })
        .addFunction(
            "notifications",
            +[](LuaChannelWaiter *self) { return self->notifications(); })
        .endClass()
        .deriveClass<DevFilter, Device>("DevFilter")
        .addConstructorFrom<SmartNodePtr<DevFilter>, void(const std::string &, Node *)>()
        .endClass()
        .deriveClass<DevPulsation, Device>("DevPulsation")
        .addConstructorFrom<SmartNodePtr<DevPulsation>, void(const std::string &, Node *)>()
        .endClass()
        .deriveClass<DevSampler, Device>("DevSampler")
        .addConstructorFrom<SmartNodePtr<DevSampler>, void(const std::string &, Node *)>()
        .endClass()
        .deriveClass<DevWorker, Device>("DevWorker")
        .addConstructorFrom<SmartNodePtr<DevWorker>, void(const std::string &, Node *)>()
        .endClass()
        .deriveClass<DevWorkerPool, DevWorker>("DevWorkerPool")
        .addConstructorFrom<SmartNodePtr<DevWorkerPool>, void(const std::string &, Node *)>()
        .endClass()
        .deriveClass<DevBatcher, Device>("DevBatcher")
        .addConstructorFrom<SmartNodePtr<DevBatcher>, void(const std::string &, Node *)>()
        .endClass()
        .deriveClass<DevStats, Device>("DevStats")
        .addConstructorFrom<SmartNodePtr<DevStats>, void(const std::string &, Node *)>()
        .endClass()
        .deriveClass<DevPlayer, Device>("DevPlayer")
        .addConstructorFrom<SmartNodePtr<DevPlayer>, void(const std::string &, Node *)>()
        .endClass()
        .deriveClass<DevRecorder, Device>("DevRecorder")
        .addConstructorFrom<SmartNodePtr<DevRecorder>, void(const std::string &, Node *)>()
        .endClass()
        .deriveClass<DevMessage, Device>("DevMessage")
        .addConstructorFrom<SmartNodePtr<DevMessage>, void(const std::string &, Node *)>()
        .addFunction(
            "set_message_path",
            +[](DevMessage *self, const std::string & path) -> bool { return self->set_message_path(path); })
        .addFunction("set_trigger_mode", &DevMessage::set_trigger_mode)
        .endClass()
        .endNamespace()
        .endNamespace();

    LuaUtilApi::declare_node_classes<Device,
                                     Core,
                                     Channel,
                                     ACoreObject,
                                     DevFilter,
                                     DevPulsation,
                                     DevSampler,
                                     DevWorker,
                                     DevWorkerPool,
                                     DevBatcher,
                                     DevStats,
                                     DevPlayer,
                                     DevRecorder,
                                     DevMessage>(vm.lua_state());
}

LuaCoreApi::LuaChannelHandler::LuaChannelHandler() = default;

LuaCoreApi::LuaChannelHandler::~LuaChannelHandler() = default;

void LuaCoreApi::LuaChannelHandler::handle(Channel *c)
{
    // not held during the call: the function may set or remove observers
    std::shared_ptr<LuaUtilApi::LuaObserverSlot> slot;
    {
        std::lock_guard lock(_mutex_map);
        auto it = _map_handler.find(c);
        if (it == _map_handler.end())
            return;
        slot = it->second;
    }
    slot->notify<Channel *>(c);
}

void LuaCoreApi::LuaChannelHandler::add_channel_obs(Channel *c, lua_State *state, luabridge::LuaRef ref)
{
    auto slot = std::make_shared<LuaUtilApi::LuaObserverSlot>(state, ref);
    std::lock_guard lock(_mutex_map);
    // swapped so the replaced function is released once the map is unlocked
    _map_handler[c].swap(slot);
}

void LuaCoreApi::LuaChannelHandler::remove_channel_obs(Channel *c)
{
    decltype(_map_handler)::node_type removed;
    std::lock_guard lock(_mutex_map);
    removed = _map_handler.extract(c);
}

void LuaCoreApi::LuaChannelHandler::retire()
{
    decltype(_map_handler) retired;
    {
        std::lock_guard lock(_mutex_map);
        retired.swap(_map_handler);
    }
    for (const auto & [_, slot] : retired)
        slot->retire();
}

} // namespace sihd::lua
