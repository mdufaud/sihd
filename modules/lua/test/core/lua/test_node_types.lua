local core = sihd.core.Core("core", nil)
local filter = sihd.core.DevFilter("filter", core)
local pool = sihd.core.DevWorkerPool("pool", core)
local channel = core:add_channel("channel", "int", 1)
local group = sihd.util.Node("group", core)
local plain = sihd.util.Named("plain", group)

-- every way to reach a node gives its own class
assert(core.filter:set_conf({}))
assert(core:find("filter"):set_conf({}))
assert(core:get_child("filter"):set_conf({}))
assert(core:children()["filter"].obj:set_conf({}))
assert(core:find("group.plain"):root():find_channel("channel") == channel)
assert(filter:parent():find_channel("channel") == channel)
assert(core.group.plain:parent():get_child("plain") == plain)

assert(core.channel:write(0, 42))
assert(core.channel:read(0) == 42)
assert(channel:read(0) == 42)

-- the most derived class, not its bound parent
assert(core.pool.is_running ~= nil)

-- the same node compares equal however it was reached
assert(core.filter == filter)
assert(core.filter == core:find("filter"))
assert(core.pool == pool)
assert(core.channel == channel)
assert(core.channel == core:find_channel("channel"))
assert(filter:parent() == core)
assert(core.filter ~= core.pool)
assert(core.group == group)

-- a class without binding keeps its closest bound parent
assert(core.group.plain == plain)
assert(core.group.plain.set_conf == nil)
assert(core.group.set_conf == nil)
assert(core.group.get_child ~= nil)

assert(core.missing == nil)
assert(core:find("missing") == nil)
assert(core:get_child("missing") == nil)
assert(core:parent() == nil)
