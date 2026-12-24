local gps = sihd.gps

local core = sihd.core.Core("core", nil)
local nmea = gps.DevNmea("nmea", core)
assert(nmea:set_buffer_capacity(1024))
assert(not nmea:set_buffer_capacity(0))

local gpsd = gps.DevGpsd("gpsd", nil)
assert(gpsd:set_host("localhost") and gpsd:set_port(2947))
assert(gpsd:set_device("/dev/ttyUSB0"))
assert(gpsd:set_device('a"b') == false)
local locator = gps.DevLocator("locator", nil)
assert(locator:set_report_interval(500) and locator:set_high_accuracy(true))
assert(not locator:set_report_interval(-1))

local serial = sihd.sys.DevSerial("serial", nil)
assert(serial:set_device("/dev/sihd-no-such-port"))
assert(serial:set_baud_rate(4800) and serial:set_data_bits(8))
assert(serial:set_parity("none") and serial:set_stop_bits("one") and serial:set_flow_control("none"))
assert(serial:set_poll_timeout(10) and serial:set_write_timeout(10) and serial:set_buffer_capacity(64))
assert(not serial:set_parity("mark"))
assert(serial:set_conf({baud_rate = 9600}))
assert(serial:init())
assert(serial:start() == false)

assert(core:init())
assert(core:start())
local rx = nmea:find_channel("rx")
local position = nmea:find_channel("position")
local mode = nmea:find_channel("mode")
local satellites = nmea:find_channel("satellites")
local utc = nmea:find_channel("utc")

local epoch = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W\r\n"
              .. "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n"
assert(rx:write_array(sihd.util.ArrChar.new(epoch)))
assert(utc:read(0) == 0)
assert(rx:write_array(sihd.util.ArrChar.new("$GPRMC,123520,A,4807.038,N,01131.000,E,,,230394,,\r\n")))
assert(utc:read(0) == 764426119 * 1000000000)
assert(math.abs(position:read(0) - (48 + 7.038 / 60)) < 1e-9)
assert(position:read(2) == 545.4)
assert(mode:read(0) == 3)
assert(satellites:read(0) == 8)
assert(satellites:read(1) == -1)

assert(core:stop())
assert(core:reset())
