local util = sihd.util
local log = util.log

local function must_raise(fn, what)
    local ok = pcall(fn)
    assert(ok == false, what .. ": expected an error, got success")
end

log.info("Process:add_argv rejects non-string, non-table arguments")
do
    local proc = sihd.sys.Process()
    must_raise(function() proc:add_argv(42) end, "add_argv(number)")
    must_raise(function() proc:add_argv(true) end, "add_argv(bool)")
    -- the valid forms must not raise
    proc:add_argv("echo")
    proc:add_argv({ "hello", "world" })
end

log.info("Process:stdout_to / stderr_to reject non-function callbacks")
do
    local proc = sihd.sys.Process()
    must_raise(function() proc:stdout_to(42) end, "stdout_to(number)")
    must_raise(function() proc:stdout_to("nope") end, "stdout_to(string)")
    must_raise(function() proc:stderr_to(42) end, "stderr_to(number)")
    must_raise(function() proc:stderr_to("nope") end, "stderr_to(string)")
end

log.info("Process:stdin_from_file refuses a running process")
do
    local proc = sihd.sys.Process()
    -- cat and sort both wait for the end of their stdin
    proc:add_argv(package.config:sub(1, 1) == "\\" and "sort" or "cat")
    proc:stdin_from("")
    proc:execute()
    must_raise(function() proc:stdin_from_file("/dev/null") end, "stdin_from_file(running)")
    proc:stdin_close()
    proc:wait_any(0)
end

log.info("Executing a nonexistent binary fails cleanly")
do
    local proc = sihd.sys.Process()
    proc:add_argv({ "no_such_binary_sihd_12345" })
    if sihd.sys.os.is_run_by_qemu() then
        -- qemu breaks posix_spawn exec-failure report: spawn "succeeds", child execve fails and _exit(127)
        proc:execute()
        proc:wait_any(0)
        assert(proc:return_code() == 127, "execute(nonexistent binary) under qemu")
    else
        must_raise(function() proc:execute() end, "execute(nonexistent binary)")
    end
end

log.info("all process bad-path assertions passed")
return true
