local channel = sihd.core.Channel("channel", "int", 1, nil)
local calls = 0
local removed, remove_error

channel:set_observer(function(notified)
    calls = calls + 1
    removed, remove_error = pcall(function()
        notified:set_observer(nil)
    end)
end)
assert(channel:write(0, 1))

assert(removed, tostring(remove_error))

assert(channel:write(0, 2))
assert(calls == 1)
