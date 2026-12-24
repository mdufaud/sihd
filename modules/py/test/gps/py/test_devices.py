import os
import tempfile

import sihd

gps = sihd.gps


def must_refuse(message, fn, *args):
    try:
        fn(*args)
    except sihd.Error as error:
        assert(error.code == sihd.ErrorCode.unknown)
        assert(str(error) == message)
        return
    assert(False)


core = sihd.core.Core("core")
nmea = gps.DevNmea("nmea", core)
assert(nmea.set_buffer_capacity(1024))
assert(not nmea.set_buffer_capacity(0))

gpsd = gps.DevGpsd("gpsd")
assert(gpsd.set_host("localhost") and gpsd.set_port(2947))
assert(gpsd.set_device("/dev/ttyUSB0"))
assert(gpsd.set_device('a"b') is False)
locator = gps.DevLocator("locator")
assert(locator.set_report_interval(500) and locator.set_high_accuracy(True))
assert(not locator.set_report_interval(-1))

serial = sihd.sys.DevSerial("serial")
assert(serial.set_device("/dev/sihd-no-such-port"))
assert(serial.set_baud_rate(4800) and serial.set_data_bits(8))
assert(serial.set_parity("none") and serial.set_stop_bits("one") and serial.set_flow_control("none"))
assert(serial.set_poll_timeout(10) and serial.set_write_timeout(10) and serial.set_buffer_capacity(64))
assert(not serial.set_parity("mark"))
assert(serial.init())
assert(serial.start() is False)

assert(core.init())
assert(core.start())
rx = nmea.find_channel("rx")
position = nmea.find_channel("position")
mode = nmea.find_channel("mode")
satellites = nmea.find_channel("satellites")
utc = nmea.find_channel("utc")

epoch = ("$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W\r\n"
         "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n")
assert(rx.write_array(sihd.util.ArrChar(epoch)))
assert(utc.read(0) == 0)
assert(rx.write_array(sihd.util.ArrChar("$GPRMC,123520,A,4807.038,N,01131.000,E,,,230394,,\r\n")))
assert(utc.read(0) == 764426119 * 1000000000)
assert(abs(position.read(0) - (48 + 7.038 / 60)) < 1e-9)
assert(position.read(2) == 545.4)
assert(mode.read(0) == 3)
assert(satellites.read(0) == 8)
assert(satellites.read(1) == -1)

assert(core.stop())
assert(core.reset())

with tempfile.TemporaryDirectory() as directory:
    path = os.path.join(directory, "gpsd")
    server = sihd.net.DevTcpServer("server")
    assert(server.set_unix_path(path))
    assert(server.init())
    assert(server.start())
    client = gps.DevGpsd("client")
    assert(client.set_unix_path(path))
    assert(client.init())
    assert(client.start())
    must_refuse("DevGpsd: cannot change the device while running", client.set_device, "/dev/ttyUSB0")
    assert(client.stop())
    assert(server.stop())

master, slave = os.openpty()
running = sihd.sys.DevSerial("running")
assert(running.set_device(os.ttyname(slave)) and running.init() and running.start())
for what, setter, value in (("device", running.set_device, "/dev/null"),
                            ("baud rate", running.set_baud_rate, 9600),
                            ("data bits", running.set_data_bits, 8),
                            ("parity", running.set_parity, "none"),
                            ("stop bits", running.set_stop_bits, "one"),
                            ("flow control", running.set_flow_control, "none"),
                            ("poll timeout", running.set_poll_timeout, 10),
                            ("buffer capacity", running.set_buffer_capacity, 64)):
    must_refuse("DevSerial: cannot change the %s while running" % what, setter, value)
assert(running.set_write_timeout(10))
assert(running.stop())
assert(running.set_baud_rate(9600))
os.close(slave)
os.close(master)
