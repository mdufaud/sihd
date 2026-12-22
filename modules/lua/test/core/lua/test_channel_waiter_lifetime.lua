local alive = setmetatable({}, { __mode = "v" })

local waiter
do
    local channel = sihd.core.Channel("channel", "int", 1, nil)
    alive[1] = channel
    waiter = sihd.core.ChannelWaiter(channel)
end
collectgarbage("collect")
collectgarbage("collect")

assert(alive[1] ~= nil, "channel collected while the waiter built on it is alive")
