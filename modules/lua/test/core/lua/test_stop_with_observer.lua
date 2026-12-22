local core = sihd.core.Core("core", nil)
local pulsation = sihd.core.DevPulsation("pulsation", core)
assert(pulsation:set_conf({ frequency = 1000 }))
assert(core:init())
assert(core:start())

pulsation:get_channel("heartbeat"):set_observer(function() end)
assert(pulsation:get_channel("activate"):write(0, true))
sihd.util.time.msleep(50)

assert(core:stop())
