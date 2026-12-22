#include <sihd/lua/LuaGil.hpp>
#include <sihd/lua/Vm.hpp>

namespace sihd::lua
{

void LuaGil::lock()
{
    const auto self = std::this_thread::get_id();
    {
        auto guard = _waitable.guard();
        if (_depth > 0 && _owner == self)
        {
            ++_depth;
            return;
        }
    }
    auto guard = _waitable.wait_guard([this] { return _depth == 0; });
    _owner = self;
    _depth = 1;
}

void LuaGil::unlock()
{
    auto guard = _waitable.guard();
    if (_depth == 0 || _owner != std::this_thread::get_id())
        return;
    if (--_depth == 0)
    {
        _owner = std::thread::id();
        _waitable.notify();
    }
}

int LuaGil::release_save()
{
    auto guard = _waitable.guard();
    if (_depth == 0 || _owner != std::this_thread::get_id())
        return 0;
    const int depth = _depth;
    _depth = 0;
    _owner = std::thread::id();
    _waitable.notify();
    return depth;
}

void LuaGil::acquire_restore(int depth)
{
    if (depth == 0)
        return;
    auto guard = _waitable.wait_guard([this] { return _depth == 0; });
    _owner = std::this_thread::get_id();
    _depth = depth;
}

LuaGilGuard::LuaGilGuard(lua_State *state): _gil(Vm::shared_gil(state))
{
    if (_gil != nullptr)
        _gil->lock();
}

LuaGilGuard::~LuaGilGuard()
{
    if (_gil != nullptr)
        _gil->unlock();
}

LuaGilRelease::LuaGilRelease(lua_State *state): _gil(Vm::shared_gil(state)), _depth(0)
{
    // a coroutine the script created is not registered: its universe is
    if (_gil == nullptr && state != nullptr)
        _gil = Vm::shared_gil(Vm::main_state(state));
    if (_gil != nullptr)
        _depth = _gil->release_save();
}

LuaGilRelease::~LuaGilRelease()
{
    if (_gil != nullptr)
        _gil->acquire_restore(_depth);
}

} // namespace sihd::lua
