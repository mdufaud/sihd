# py

Python bindings for sihd, built on pybind11. The build produces the extension module `sihd`, whose submodules `sihd.util`, `sihd.sys`, `sihd.core`, `sihd.net`, `sihd.gps`, `sihd.zlib` and `sihd.http` expose the sihd classes and functions of the modules compiled in. `PyApi` lets each binding register itself into the module before the interpreter imports it.

| | |
|---|---|
| Depends on | any of `util`, `sys`, `core`, `zlib`, `net`, `gps`, `http` that are in the build |
| External libraries | pybind11, python3 (3.15) |
| Platforms | Linux |
| Build | `make py=1 m=util,sys,core,net,http,py` (`py=1` is required; a lone `m=py` builds no bindings) |
| Header | `#include <sihd/py/PyApi.hpp>` |

## Capabilities

### Embedding and registration

- `PyApi::add_api(std::string_view name, std::function<void(PyApi::PyModule &)>)`: register a submodule loader. The bindings call it from a static constructor, so the loader runs before `main()`.
- `PyApi::set_api_to_module(pybind11::module &)`: called by the generated `PYBIND11_MODULE(sihd)` entry point; loads every registered loader and sets `sihd.Error` and `sihd.ErrorCode`. A raised `sihd.Error` carries its `code` as a `sihd.ErrorCode`.
- `PyApi::PyModule`: wraps the `sihd` module object. `module()` returns the `pybind11::module`, `load(name)` runs a registered loader once, `is_loaded(name)` tells whether it already ran.

### Reachable from Python (`sihd.<module>`)

- `add_child` and `add_child_name` keep the child alive as long as the Python object of the parent they were called on, which a chained call (`root.get_child("a").add_child(x)`) may drop at once: keep a reference to that parent. `ChannelWaiter` keeps the channels it observes alive. A second `set_observer` replaces the first. An error raised by an observer is reported as unraisable.
- A node deleted by its parent (`reset()`, `remove_children`) leaves its script handle dangling: collecting the handle is safe, calling it is not. Drop the handles of a device before resetting its parent.
- `util`: `Node`, `Named`, `Configurable`, `Node.ChildEntry`, `AService`, `ServiceController`, `IClock`, `SystemClock`, `SteadyClock`, `Waitable`, `Scheduler`, `Splitter`, `Timestamp` (`nanoseconds`), `Duration`, `IArray` and typed arrays (`ArrChar` and the others); submodules `log`, `types`, `thread`, `time`.
- `sys`: `Uuid`, `ProcessInfo`, `Color`, `Bitmap`, `DevSerial`; submodules `fs` (`exists`, `is_file`, `is_dir`, `children`, `recursive_children`, `normalize`, `combine`, `remove_file`, ...), `os` (`pid`, `current_rss`, `peak_rss`, `max_fds`, `is_run_by_debugger`, ...), `user` (`is_root`, `name`; `name` returns `None` on failure), `signal` (`stop_received`, `should_stop`, `reset_received`, ...), `screenshot` (`take_screen`, `take_under_cursor`, `take_focused`, `take_window_name`).
- `core`: `Channel` (`write`, `write_array`, `read`, `copy_to`, `size`, `resize`, `set_observer`, `notify`), `Device` (`add_channel`, `setup`, `init`, `start`, `stop`, `reset`), `Core`, `ACoreObject`, `ChannelWaiter` (`observe`, `wait`, `wait_for`, `prev_wait`, `prev_wait_for`), `DevFilter`, `DevPulsation`, `DevSampler`, `DevWorker`, `DevWorkerPool`, `DevBatcher`, `DevStats`, `DevPlayer`, `DevRecorder`, `DevMessage` (`set_message_path`, `set_trigger_mode`).
- `net`: `IpAddr` (`localhost`, `set_hostname`, `has_ip`, `is_ipv4`, `is_ipv6`, `port`, `str`, subnet functions), `DevTcpClient`, `DevTcpServer`, `DevUdpSender`, `DevUdpReceiver`, `NetInterface` (`get_all_interfaces` as a dict, `Kind`, `addresses`, every accessor), `route.find` / `route.defaults_ipv4` / `route.defaults_ipv6`, `dns.servers(resolver_timeout)`, `ClientFrame` (`encode`, `decode`, `client_id`, `payload`, `header_size`), `NetMonitor([run_timeout])` (`open`, `is_open`, `set_run_timeout`, `run` then `events`). Errors raise `sihd.Error`.
- `wifi`: `Security`, `Backend`, `State`, `Link`, `AccessPoint`, `KnownNetwork`, `link`, `access_points`, `security_of(bytes, privacy)`, `scan`, `backend`, `state`, both `connect` overloads, `disconnect`, `known_networks`, `forget`, `Monitor([run_timeout])` (`open(interface)`, `is_open`, `run` then `events` of `Monitor.Event`, `Monitor.Event.Type`), and the passive 802.11 decoders (`dissect_radiotap`, `dissect_80211`, `Packet`, `Radiotap`, `Frame`, `Addresses`, the `parse_*` management and LLC parsers, the `ies` submodule). Errors raise `sihd.Error`, `Monitor.open` included.
- `gps`: `Fix` (`Fix.Mode`), `Sentence`, the `parse_*` functions with `Gga`, `Rmc`, `Gsa`, `Gsv` (`Gsv.Satellite`), `NmeaTracker` (`feed`, `fix`, `reset`), `DevNmea`, `DevGpsd`, `DevLocator`. Absent values are `None`. Errors raise `sihd.Error`, the setters of `DevGpsd`, `DevLocator` and `DevSerial` called while running included.
- `bt`: `AddressType`, `Transport`, `WriteType`, `AdapterInfo`, `bluetooth_enabled`, `list_adapters`, the `set_adapter_*` functions, `ScanFilter`, `ScanResult`, `Scanner`, `GattDescriptor`, `GattCharacteristic` (`GattCharacteristic.Property`), `GattService`, `GattNotification`, `DeviceInfo`, `PairingRequest` (`PairingRequest.Kind`), `PairingAnswer`, `Device` (`Device.Event`), `LocalCharacteristic` (`on_read` and `on_write` are write-only properties, `None` clears them), `LocalService`, `GattServer`, `Advertisement`, `Advertiser`, `Socket` (its constructors with arguments connect and raise like its members). Bytes are `bytes`. Observers and handlers run on the backend threads under the GIL; an error they raise is reported as unraisable. Errors raise `sihd.Error`.
- `zlib`: `DevDeflate` (`set_mode`, `set_level`, `set_format`), `DevInflate` (`set_mode`, `set_output_capacity`). `Deflater` and `Inflater` are not bound: the standard `zlib` and `gzip` modules cover them.
- `http`: `Navigator` (configuration only: `set_*`, `clear_auth`, `clear_headers`, `cookies`, `save_cookies`, `load_cookies`, `set_proxy`; the request methods are not bound to Python), `RequestOptions` (read-write properties), `Multipart`, `Progress`, `HttpRequest`, `HttpResponse`, `NavigatorResponse`, `WebService`, `HttpServer` (`set_port`, `get_port`, `set_root_dir`, `set_cors_origin`, `request_stop`, `is_running`).

## Example

```cpp
#include <pybind11/embed.h>

void run_node_script()
{
    pybind11::scoped_interpreter guard{};
    pybind11::eval_file("test/util/py/test_node.py");
}
```

Adapted from `modules/py/test/util/TestPyUtilApi.cpp` (`test_pyutil_node`), which runs the script through one interpreter owned by a gtest environment (`modules/py/test/PyInterpreter.hpp`).

```python
import sihd

root = sihd.util.Node("root")
parent1 = sihd.util.Node("parent1", root)
named1 = sihd.util.Named("child", sihd.util.Node("sub_parent", parent1))

assert(root.find("parent1") == parent1)
assert(parent1.parent() == root)
```

Adapted from `modules/py/test/util/py/test_node.py`.

The `sihd` extension must be importable by the embedding interpreter (for example by putting the build's `lib` directory on `PYTHONPATH`); the test runner exports `LIB_PATH` for this. The embedding example above is not compiled or run here.

## Scripting

Exposed to Python as the `sihd` package (this module is the Python binding layer). Not exposed to Lua.
