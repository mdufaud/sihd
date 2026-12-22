local runner = setmetatable({}, { __mode = "v" })
local channel = sihd.core.Channel("channel", "int", 1, nil)

collectgarbage("stop")
channel:set_observer(function()
    runner[1] = coroutine.running()
end)
assert(channel:write(0, 1))
assert(runner[1] ~= nil)

collectgarbage("collect")
collectgarbage("collect")

assert(runner[1] ~= nil, "the coroutine of a registered observer was collected")
