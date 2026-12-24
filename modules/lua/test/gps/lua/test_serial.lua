local serial = sihd.sys.DevSerial("serial", nil)
assert(serial:set_device(serial_path))
assert(serial:init())
assert(serial:start())

local setters = {
    {"device", serial.set_device, "/dev/null"},
    {"baud rate", serial.set_baud_rate, 9600},
    {"data bits", serial.set_data_bits, 8},
    {"parity", serial.set_parity, "none"},
    {"stop bits", serial.set_stop_bits, "one"},
    {"flow control", serial.set_flow_control, "none"},
    {"poll timeout", serial.set_poll_timeout, 10},
    {"buffer capacity", serial.set_buffer_capacity, 64},
}
for _, setter in ipairs(setters) do
    local what, fn, value = table.unpack(setter)
    local ok, err = pcall(fn, serial, value)
    assert(ok == false)
    assert(err.code == sihd.ErrorCode.unknown)
    assert(err.message == "DevSerial: cannot change the " .. what .. " while running")
end
assert(serial:set_write_timeout(10))
assert(serial:stop())
assert(serial:set_baud_rate(9600))
