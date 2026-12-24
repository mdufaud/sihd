# lua

Lua 5.3 bindings for sihd. `sihd::lua::Vm` embeds a Lua state in a C++ program, and per-module binding files register sihd classes and functions in that state under the global `sihd` table. Each binding is compiled only when its sihd module is part of the build, so the set of bindings depends on the build.

| | |
|---|---|
| Depends on | `util`, plus any of `sys`, `core`, `json`, `csv`, `zip`, `zlib`, `net`, `gps`, `http` that are in the build |
| External libraries | lua 5.3, luabridge3 |
| Platforms | all (the `net` and `http` bindings are not built for web) |
| Build | `make lua=1 m=util,sys,core,lua` (`lua=1` is required; list the sihd modules whose bindings you want next to `lua`, a lone `m=lua` builds no bindings) |
| Header | `#include <sihd/lua.hpp>` (umbrella), or `#include <sihd/lua/Vm.hpp>` |

## Capabilities

The header `sihd/lua/config.hpp` is generated in the build directory and defines `SIHD_LUA_WITH_<MODULE>` for each binding compiled. `sihd/lua.hpp` includes only the binding headers whose define is set.

### Embedding

- `Vm`: owns a `lua_State` created by its default constructor, or borrows one through `Vm(lua_State *)` or `set_state()`.
- `Vm::new_state()`, `Vm::close_state()`, `Vm::set_state(lua_State *)`: replace or release the state.
- `Vm::do_file(path)` and `Vm::do_string(str)`: load and run a chunk, return `sihd::util::Result<void>`.
- `Vm::set_ref<T>(name, obj)`, `Vm::get_ref(name)`, `Vm::new_table()`, `Vm::ref_exists(name)`, `Vm::refs_exists({...})`: read and write Lua globals from C++.
- `Vm::new_luathread()`, `Vm::new_thread(Vm &)`: create a coroutine state that shares the universe of the parent.
- `Vm::dump_stack(max)`, `Vm::print_stack(max, FILE *)`: stack inspection for debugging.
- `Vm::get_vm(lua_State *)`, `Vm::get_gil(lua_State *)`: recover the `Vm` or the lock of a state.
- `Vm::main_state(lua_State *)`: the state owning the universe of a coroutine. `Vm::at_close(state, key, hook)`: run `hook` when the owning `Vm` closes that universe, under the lock, before `lua_close`.
- Closing a `Vm` takes the lock and detaches the script observers first: a channel kept by C++ then notifies nothing.
- `LuaUtilApi::declare_node_classes<T...>(state)`: after binding classes derived from `Named`, declares them, each one after its base. `LuaUtilApi::node_ref(state, node)` returns a node as the most derived class declared.
- `LuaGil`: per-universe lock, reentrant per thread. `LuaGilGuard` holds it for a region; `LuaGilRelease` releases it around a blocking C++ call. `Vm` methods take the guard themselves.

### Loading bindings

- `LuaUtilApi::load_base`, `load_tools`, `load_threading`, `load_all`: util bindings. `load_all` calls the three others in order.
- `LuaSysApi::load_base`, `load_tools`, `load_files`, `load_process`, `load_all`: sys bindings. `load_base` also sets `sihd.dir` to the executable directory. `load_devices` registers `DevSerial` and is not part of `load_all`: load core first.
- `LuaGpsApi::load_base`, `load_all`: gps bindings (load core and net first).
- `LuaCoreApi::load(vm)` and `LuaCoreApi::unload(vm)`: core bindings.
- `LuaNetApi::load_base`, `load_all`; `LuaHttpApi::load_base`, `load_all`; `LuaJsonApi::load_base`, `load_all`; `LuaCsvApi::load_base`, `load_all`; `LuaZipApi::load_base`, `load_all`; `LuaZlibApi::load_base`, `load_all` (load core first).
- Load the util bindings before the other ones, as `luabin` and the core tests do.

### Reachable from scripts (`sihd.<module>`)

- `sihd.Error`: raised by a failing binding, caught with `pcall`; `code` compares to `sihd.ErrorCode.<name>` (the `sihd::util::ErrorCode` names), `message`, `retryable()`.
- `add_child` and `add_child_name` keep the child alive as long as the parent handle they were called on, which a chained call (`root:get_child("a"):add_child(x)`) may drop at once: keep that handle in a variable. A `ChannelWaiter` keeps its channel alive. A second `set_observer` replaces the first, and an observer may remove itself.
- A node read from the tree (`core.filter`, `find`, `get_child`, `parent`, `root`, the `obj` of `children()`) has its own class: `core.filter:set_conf({...})`, `core.channel:write(0, 1)`. A class without binding is given as its closest bound parent. Two handles of a node are equal (`==`).
- `ChannelWaiter:observe(channel)` accepts a channel and `observing()` returns one.
- `File:write(str, n)` drops the last `n` bytes and raises `invalid_argument` when `n` is past the string.
- A node deleted by its parent (`reset()`, `remove_children`) leaves its script handle dangling: collecting the handle is safe, calling it is not. Drop the handles of a device before resetting its parent.
- `util` (`LuaUtilApi`): `Node`, `Named`, `AService`, `ServiceController`, `IArray` and typed arrays (`ArrBool` to `ArrDouble`), `Splitter`, `Timestamp`, `Duration`, `Random`, `IClock`, `SystemClock`, `SteadyClock`, `Waitable`, `Scheduler` (`add_task`, `start`, `stop`), `Worker`, `StepWorker`; namespaces `time`, `thread`, `str`, `num`, `endian`, `log` (`info`, `error`, ... `console`, `stream`, `clear`).
- `sys` (`LuaSysApi`): `Uuid`, `ProcessInfo`, `Color`, `Bitmap`, `FileMutex`, `Process`, `ProcFuture`, `File`, `LineReader`; namespaces `sihd.sys.fs`, `sihd.sys.os`, `sihd.sys.user` (`name` returns `nil` on failure), `sihd.sys.signal`, `sihd.sys.screenshot`.
- `core` (`LuaCoreApi`): `Device`, `Core`, `Channel` (`read`, `write`, `write_array`, `set_observer`), `ACoreObject`, `ChannelWaiter`, `DevFilter`, `DevPulsation`, `DevSampler`, `DevWorker`, `DevWorkerPool`, `DevBatcher`, `DevStats`, `DevPlayer`, `DevRecorder`, `DevMessage`.
- `net` (`LuaNetApi`): `IpAddr`, `sihd.net.ip_addr(host[, port])`, `DevTcpClient`, `DevTcpServer`, `DevUdpSender`, `DevUdpReceiver`, `NetInterface` (`get_all_interfaces`, kinds in `NetInterface.Kind`), `route.find` / `route.defaults_ipv4` / `route.defaults_ipv6`, `dns.servers`, `ClientFrame` (`new`, `encode`, `decode`, `client_id`, `payload`, `header_size`), `NetMonitor` (`set_run_timeout`, `open`, `is_open`, `run` then `events`). Failures raise a bound `Error`.
- `wifi` (`LuaWifiApi`): enums `Security`, `Backend`, `State`, `Link`, `AccessPoint`, `KnownNetwork`, `link`, `access_points`, `security_of` (a string of elements), `scan`, `backend`, `state`, `connect(interface, ssid[, passphrase], timeout)`, `disconnect`, `known_networks`, `forget`, `Monitor` (`set_run_timeout`, `open(interface)`, `is_open`, `run` then `events` of `Monitor.Event`, `Monitor.Event.Type`), and the passive 802.11 decoders (`dissect_radiotap`, `dissect_80211`, `Packet`, `Radiotap`, `Frame`, `Addresses`, the `parse_*` management and LLC parsers, the `ies` namespace). Timeouts are a `Duration` or nanoseconds. Failures raise a bound `Error`.
- `gps` (`LuaGpsApi`): `Fix` (`Fix.Mode`), `Sentence`, the `parse_*` functions with `Gga`, `Rmc`, `Gsa`, `Gsv` (`Gsv.Satellite`), `NmeaTracker` (`feed`, `fix`, `reset`), `DevNmea`, `DevGpsd`, `DevLocator`. Absent values are `nil`. Failures raise a bound `Error`, the setters of `DevGpsd`, `DevLocator` and `DevSerial` called while running included. `sihd.sys.DevSerial` comes from `LuaSysApi::load_devices`.
- `bt` (`LuaBtApi`): enums `AddressType`, `Transport`, `WriteType`, `AdapterInfo`, `bluetooth_enabled`, `list_adapters`, the `set_adapter_*` functions, `ScanFilter`, `ScanResult`, `Scanner`, `GattDescriptor`, `GattCharacteristic` (`GattCharacteristic.Property`), `GattService`, `GattNotification`, `DeviceInfo`, `PairingRequest` (`PairingRequest.Kind`), `PairingAnswer`, `Device` (`Device.Event`), `LocalCharacteristic` (`set_on_read`, `set_on_write`, nil clears), `LocalService`, `GattServer`, `Advertisement`, `Advertiser`, `Socket` (empty constructor only: `connect_*` and `listen_*` raise the bound `Error` a constructor could not). Bytes are strings, timeouts a `Duration` or nanoseconds. Observers and handlers run through the Lua thread runner. Failures raise a bound `Error`.
- `http` (`LuaHttpApi`): `Navigator` (`get`, `post`, `put`, `del`, `download`, ...), `RequestOptions`, `Multipart`, `HttpRequest`, `HttpResponse`, `WebService`, `HttpServer`.
- `json` (`LuaJsonApi`): `sihd.json.decode` / `parse`, `sihd.json.encode` / `dump`.
- `csv` (`LuaCsvApi`): `CsvReader`, `CsvWriter`, `CsvRecorder` (`set_path`; load core first).
- `zip` (`LuaZipApi`): `ZipFile`.
- `zlib` (`LuaZlibApi`): `Deflater` (formats in `Deflater.Format`, `deflate_stream`, `deflate_message`, `output_bound`), `Inflater` (`inflate_stream`, `inflate_message`), `DevDeflate`, `DevInflate`; buffers are lua strings. Failures raise a bound `Error`.

## Example

```cpp
#include <sihd/lua/Vm.hpp>
#include <sihd/lua/core/LuaCoreApi.hpp>
#include <sihd/lua/util/LuaUtilApi.hpp>

void run_channel_script()
{
    sihd::lua::Vm vm;

    sihd::lua::LuaUtilApi::load_base(vm);
    sihd::lua::LuaUtilApi::load_tools(vm);
    sihd::lua::LuaCoreApi::load(vm);

    auto res = vm.do_file("test/core/lua/test_channel.lua");
    if (!res)
        return;
}
```

Adapted from `modules/lua/test/core/TestLuaCoreApi.cpp` (`test_luacoreapi_channel`).

Script side, the body of `modules/lua/test/core/lua/test_channel.lua` (first lines):

```lua
local core = sihd.core.Core("core", nil)
local ch_bool = sihd.core.Channel("ch_bool", "bool", 1, core)

assert(ch_bool:name() == "ch_bool")
assert(ch_bool:write(0, true))
assert(ch_bool:read(0) == true)
```

Adapted from `modules/lua/test/core/lua/test_channel.lua`.

## Scripting

Exposed to Lua through the `sihd` global table (this module is the Lua binding layer). Not exposed to Python. The `sihd_lua` REPL is described in `docs/modules/luabin.md`.
