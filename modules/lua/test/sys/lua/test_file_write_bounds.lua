local fs = sihd.sys.fs
local scratch = fs.make_tmp_directory(fs.combine(fs.tmp_path(), "sihd_lua_"))
local file = sihd.sys.File()
file:open(fs.combine(scratch, "file.txt"), "w")

local written, result = pcall(function()
    return file:write("abc", 4)
end)

file:close()
fs.remove_directories(scratch)

assert(written == false, "a count past the string was accepted: " .. tostring(result))
