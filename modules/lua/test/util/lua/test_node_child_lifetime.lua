local alive = setmetatable({}, { __mode = "v" })
local root = sihd.util.Node("root", nil)

do
    local child = sihd.util.Named("child", nil)
    alive[1] = child
    root:add_child(child)
end
collectgarbage("collect")
collectgarbage("collect")

assert(alive[1] ~= nil, "child collected while its parent still holds it")
