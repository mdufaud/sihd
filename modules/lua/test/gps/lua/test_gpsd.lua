local gps = sihd.gps

local path = os.tmpname()
os.remove(path)

local server = sihd.net.DevTcpServer("server", nil)
assert(server:set_unix_path(path))
assert(server:init())
assert(server:start())

local gpsd = gps.DevGpsd("gpsd", nil)
assert(gpsd:set_unix_path(path))
assert(gpsd:init())
assert(gpsd:start())

local ok, err = pcall(gpsd.set_device, gpsd, "/dev/ttyUSB0")
assert(ok == false)
assert(err.message == "DevGpsd: cannot change the device while running")

assert(gpsd:stop())
assert(gpsd:set_device("/dev/ttyUSB0"))
assert(server:stop())
os.remove(path)
