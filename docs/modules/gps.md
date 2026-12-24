# gps

GPS fixes from a serial NMEA receiver, a gpsd server, an Android application or the Windows location service, the devices publishing them on the same channels whatever the source (the Android application only prints them). NMEA 0183 decoding is usable alone, without any device.

| | |
|---|---|
| Depends on | `net` |
| External libraries | none (Windows: `Windows.Devices.Geolocation` of the system) |
| Platforms | all but web, see below |
| Build | `make m=gps` |
| Header | `#include <sihd/gps.hpp>` |

| Source | Linux | Windows | Android |
|---|---|---|---|
| serial receiver (`sys::DevSerial` + `DevNmea`) | yes | yes | yes |
| gpsd server (`DevGpsd` + `DevNmea`) | yes | yes | yes |
| system location service (`Locator`, `DevLocator`) | no, the start fails | yes | no, the start fails |
| NMEA sentences of the Android `LocationManager` | no | no | demo application |

On Android the demo overlay (`modules/gps/android/`) writes the sentences of the GNSS receiver to a pipe and starts the `nmea_android --nmea-fd N` program, which reads it with `sys::LineReader` and `NmeaTracker`. The library has no Android code of its own.

## Capabilities

### Fix

`Fix` is one position report. A value the source did not give is an empty `std::optional`; `mode` is `Fix::Mode::none` without a fix.

| Field | Unit |
|---|---|
| `utc` | `Timestamp`, date and time |
| `latitude`, `longitude` | signed degrees, north and east positive |
| `altitude` | metres above mean sea level (see [Limits](#limits) for Windows) |
| `speed` | metres per second over ground |
| `course` | degrees from true north |
| `pdop`, `hdop`, `vdop` | dilution of precision |
| `satellites_used`, `satellites_in_view` | count |
| `mode` | `none`, `fix_2d`, `fix_3d` |

### NMEA

- `parse_sentence(line)`: one line, with or without its end of line, into a `Sentence` (`talker`, `type`, `fields`). The checksum is optional but checked when present.
- `parse_gga`, `parse_rmc`, `parse_gsa`, `parse_gsv` take a `Sentence` and return `Gga`, `Rmc`, `Gsa`, `Gsv` (`Gsv::Satellite`). Empty fields are empty optionals. Another sentence type or a malformed field is `invalid_argument`.
- `NmeaTracker`: `feed(line)` returns true when an epoch closed, `fix()` is the last closed one, `reset()` forgets everything.

The sentences and the grouping into epochs are described in [`docs/protocols/nmea.md`](../protocols/nmea.md).

### Devices

`DevNmea` and `DevLocator` publish the same channels:

| Channel | Type | Content | Unknown |
|---|---|---|---|
| `position` | double[3] | latitude, longitude (degrees), altitude (metres) | NaN |
| `motion` | double[2] | speed (m/s), course (degrees) | NaN |
| `dop` | double[3] | PDOP, HDOP, VDOP | NaN |
| `mode` | int | 0 no fix, 2 2D, 3 3D | 0 |
| `satellites` | int[2] | used, in view | -1 |
| `utc` | long | nanoseconds since the Unix epoch | 0 |

`utc` is written last: observe it as the tick of a report, the other channels are then up to date. Every write notifies, also with an unchanged value.

- `DevNmea`: decodes the bytes written to its `rx` channel, in the thread that writes them. Link `rx` to the `rx` of a `DevSerial` or a `DevGpsd`. Lines not starting with `$` are ignored, lines longer than 512 bytes are dropped. Conf: `buffer_capacity` (4096), the size of an unlinked `rx`.
- `DevGpsd`: a `net::DevTcpClient` of a gpsd server, which asks for the NMEA stream on each connection. Conf: `host` (`localhost`), `port` (2947), `device` (the receiver to watch as gpsd names it, every receiver when empty, refused while running) and the other keys of `DevTcpClient`. `set_device` throws `std::logic_error` while running.
- `DevLocator`: the positions of the location service. Conf: `report_interval` (milliseconds, 1000), `high_accuracy` (false), both setters throwing `std::logic_error` while running. The start fails where `Locator` is not supported, or when location is turned off or refused; it can block for up to 6 seconds, and fails at once where `Locator` is not supported. When the system ends a run, one report with every value unknown is written. It gives no DOP nor satellite count.
- `sys::DevSerial`: see [`sys`](sys.md#serial-port-and-gpio).

`Locator` is the location service without devices: `start()` blocks until `stop()`, observers are notified on each new position, `last_fix()` reads it. Conf: `report_interval` (milliseconds, 1000), `high_accuracy` (false); both setters throw `std::logic_error` while running. `Locator::supported` is true on Windows only.

## Limits

- `NmeaTracker`, and so `DevNmea`, publishes a fix when the next epoch starts: one report period late.
- GSA and GSV are attached to the GGA or RMC before them: a receiver sending them first in its cycle has its DOP, mode and satellites one cycle early.
- Several receivers behind one gpsd are mixed unless `device` is set: the output of gpsd does not name the receiver.
- An unplugged `DevSerial` is not reopened.
- A receiver sending the same sentence type twice in one cycle (`GPRMC` and `GNRMC`) gives half filled fixes.
- The last epoch of a stream that ends is not published.
- `DevLocator` reports a location refused by the system after up to 6 seconds.
- Only GGA, RMC, GSA and GSV are decoded.
- The Windows altitude reference is the one of the Windows service and may not be mean sea level.
- Not tested on a real receiver, a real gpsd, a real Windows location service or a running Android application.

## Examples

A serial receiver. Replace the `DevSerial` with a `DevGpsd` to read a gpsd server.

```cpp
#include <sihd/core/Channel.hpp>
#include <sihd/core/Core.hpp>
#include <sihd/gps/DevGpsd.hpp>
#include <sihd/gps/DevNmea.hpp>
#include <sihd/sys/DevSerial.hpp>
#include <sihd/util/Handler.hpp>

using namespace sihd::core;
using namespace sihd::gps;
using namespace sihd::util;

bool watch_serial(Core & core)
{
    auto *serial = core.add_child<sihd::sys::DevSerial>("serial");
    auto *nmea = core.add_child<DevNmea>("nmea");
    return serial->set_device("/dev/ttyACM0") && serial->set_baud_rate(9600) && nmea->add_link("rx", "..serial.rx");
}

bool watch_gpsd(Core & core)
{
    auto *gpsd = core.add_child<DevGpsd>("gpsd");
    auto *nmea = core.add_child<DevNmea>("nmea");
    return gpsd->set_host("localhost") && nmea->add_link("rx", "..gpsd.rx");
}

void run()
{
    Core core;
    if (!watch_serial(core) || !core.init())
        return;

    Device *nmea = core.get_child<Device>("nmea");
    Channel *position = nmea->find_channel("position").value();
    Channel *utc = nmea->find_channel("utc").value();
    Handler<Channel *> on_report([position](Channel *) {
        const double latitude = position->read<double>(0);
        const double longitude = position->read<double>(1);
        // ...
    });
    utc->add_observer(&on_report);

    if (!core.start())
        return;
    // ... wait
    core.stop();
    utc->remove_observer(&on_report);
    core.reset();
}
```

Decoding without any device:

```cpp
#include <string_view>

#include <sihd/gps/NmeaTracker.hpp>

void on_line(sihd::gps::NmeaTracker & tracker, std::string_view line)
{
    const sihd::util::Result<bool> closed = tracker.feed(line);
    // a refused sentence does not stop the stream
    if (closed && *closed)
    {
        const sihd::gps::Fix & fix = tracker.fix();
        // ...
    }
}
```

Adapted from `modules/gps/demo/gps_demo.cpp`, which takes one source on its command line: `--serial PATH --baud N`, `--gpsd HOST[:PORT]` or `--locator` (`make m=gps demo=1`).

## Testing

`make itest m=gps` runs the unit tests with a fake gpsd server. `make fuzztest m=gps` fuzzes the decoder.

## Scripting

Exposed to Lua (`LuaGpsApi`, `sihd.gps`) and Python (`sihd.gps`): `Fix` (`Fix.Mode`), `Sentence`, `parse_sentence`, `parse_gga`, `parse_rmc`, `parse_gsa`, `parse_gsv`, `Gga`, `Rmc`, `Gsa`, `Gsv` (`Gsv.Satellite`), `NmeaTracker` (`feed`, `fix`, `reset`), `DevNmea`, `DevGpsd`, `DevLocator`. An absent value is `nil` or `None`; a failure raises `sihd.Error`, a setter called while running included. `Locator` is not bound.
