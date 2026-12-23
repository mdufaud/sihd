-- the script coroutine that made the worker is collected before the worker runs
local calls = 0
local worker

coroutine.wrap(function()
    worker = sihd.util.Worker(function()
        calls = calls + 1
        return true
    end)
end)()
collectgarbage("collect")
collectgarbage("collect")

assert(worker:start_sync_worker("runner"))
assert(worker:stop_worker())
worker = nil
collectgarbage("collect")

assert(calls == 1, "the worker ran " .. calls .. " times")
