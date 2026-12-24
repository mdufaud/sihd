#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include <fmt/format.h>

#include <sihd/core/Channel.hpp>
#include <sihd/core/Core.hpp>
#include <sihd/gps/DevGpsd.hpp>
#include <sihd/gps/DevLocator.hpp>
#include <sihd/gps/DevNmea.hpp>
#include <sihd/sys/App.hpp>
#include <sihd/sys/DevSerial.hpp>
#include <sihd/util/Handler.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/Timestamp.hpp>
#include <sihd/util/Url.hpp>

using namespace sihd::util;
using namespace sihd::core;
using namespace sihd::gps;

SIHD_NEW_LOGGER("gps-demo");

namespace
{

struct Arguments
{
        std::string serial;
        std::string gpsd;
        std::string gpsd_device;
        bool locator = false;
        int baud = 9600;

        int sources() const { return !serial.empty() + !gpsd.empty() + locator; }
};

// one line per report: an unknown value reads nan, an unknown count -1
void print_ports(Device & device)
{
    const Channel *position = device.find_channel("position").value();
    const Channel *motion = device.find_channel("motion").value();
    const Channel *dop = device.find_channel("dop").value();
    const Channel *satellites = device.find_channel("satellites").value();
    const int64_t utc = device.find_channel("utc").value()->read<int64_t>(0);

    fmt::print("utc={} mode={} lat={:.6f} lon={:.6f} alt={:.1f} speed={:.2f} course={:.1f} hdop={:.2f} sats={}/{}\n",
               utc != 0 ? Timestamp(utc).sec_str("%FT%TZ") : std::string("-"),
               device.find_channel("mode").value()->read<int32_t>(0),
               position->read<double>(0),
               position->read<double>(1),
               position->read<double>(2),
               motion->read<double>(0),
               motion->read<double>(1),
               dop->read<double>(1),
               satellites->read<int32_t>(0),
               satellites->read<int32_t>(1));
    // a piped output shows each fix as it comes
    std::fflush(stdout);
}

// "host", "host:port" or "[ipv6]:port"
bool set_gpsd_address(DevGpsd & gpsd, const std::string & address)
{
    Url url;
    auto decoded = url.decode("tcp://" + address);
    if (SIHD_UNEXPECTED_LOG(decoded))
        return false;
    if (url.port != 0 && !gpsd.set_port(url.port))
        return false;
    return gpsd.set_host(url.host);
}

// builds the device giving the fix ports, nullptr on a refused argument
Device *add_source(Core & core, const Arguments & args)
{
    if (args.locator)
        return core.add_child<DevLocator>("locator");

    DevNmea *nmea = core.add_child<DevNmea>("nmea");
    if (!args.serial.empty())
    {
        auto *serial = core.add_child<sihd::sys::DevSerial>("serial");
        if (!serial->set_device(args.serial) || !serial->set_baud_rate(args.baud)
            || !nmea->add_link("rx", "..serial.rx"))
            return nullptr;
    }
    else
    {
        auto *gpsd = core.add_child<DevGpsd>("gpsd");
        if (!set_gpsd_address(*gpsd, args.gpsd) || !gpsd->set_device(args.gpsd_device)
            || !nmea->add_link("rx", "..gpsd.rx"))
            return nullptr;
    }
    return nmea;
}

int run_devices(sihd::sys::App & app, const Arguments & args)
{
    Core core;
    Device *source = add_source(core, args);
    if (source == nullptr || !core.init())
    {
        SIHD_LOG(error, "cannot set up the source");
        return EXIT_FAILURE;
    }

    Handler<Channel *> printer([source](Channel *) { print_ports(*source); });
    // utc is written last: the other ports are up to date
    Channel *utc = source->find_channel("utc").value();
    utc->add_observer(&printer);

    const bool started = core.start();
    if (started)
    {
        SIHD_LOG(notice, "waiting for fixes, press ctrl+C to stop");
        app.loop();
    }
    else
    {
        SIHD_LOG(error, "cannot start the source");
    }

    // a refused start leaves nothing to stop
    if (started)
        core.stop();
    utc->remove_observer(&printer);
    if (started)
        core.reset();
    return started ? EXIT_SUCCESS : EXIT_FAILURE;
}

} // namespace

int main(int argc, char **argv)
{
    sihd::sys::App app({
        .name = "gps_demo",
        .description = "Print the fixes of one GPS source: --serial, --gpsd or --locator",
    });

    Arguments args;
    app.root().bind("serial", args.serial, "serial device of an NMEA receiver");
    app.root().bind("baud", args.baud, "baud rate of the serial device");
    app.root().bind("gpsd", args.gpsd, "gpsd server, HOST[:PORT]");
    app.root().bind("device", args.gpsd_device, "receiver watched on the gpsd server, every one by default");
    app.root().bind("locator", args.locator, "location service of the system");

    app.root().on_run([&] {
        if (args.sources() != 1)
        {
            fmt::print(stderr, "exactly one of --serial, --gpsd or --locator is required\n{}", app.root().help());
            app.exit(EXIT_FAILURE);
        }
        app.exit(run_devices(app, args));
    });

    return app.run(argc, argv);
}
