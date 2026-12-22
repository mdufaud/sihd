local channel = sihd.core.Channel("channel", "int", 1, nil)
local calls = {}

channel:set_observer(function()
    calls[#calls + 1] = "first"
end)
channel:set_observer(function()
    calls[#calls + 1] = "second"
end)
assert(channel:write(0, 1))

assert(table.concat(calls, ",") == "second", "observer calls: " .. table.concat(calls, ","))
