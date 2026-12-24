local gps = sihd.gps

local function must_raise(fn, ...)
    local ok, err = pcall(fn, ...)
    assert(ok == false, "expected an error, got success")
    return err
end

local rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W"
local gga = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47"
local gsa = "$GPGSA,A,3,04,05,,09,12,,,24,,,,,2.5,1.3,2.1"
local gsv = "$GPGSV,1,1,02,01,40,083,46,02,17,308,"
local next_rmc = "$GPRMC,123520,V,,,,,,,230394,,"
local last_gga = "$GPGGA,123521,,,,,0,00,,,M,,M,,"

local tracker = gps.NmeaTracker()
assert(tracker:fix().utc == nil)
assert(tracker:fix().mode == gps.Fix.Mode.none)
for _, line in ipairs({rmc, gga, gsa, gsv}) do
    assert(tracker:feed(line) == false)
end
assert(tracker:feed(next_rmc) == true)

local fix = tracker:fix()
assert(fix.utc:nanoseconds() == 764426119 * 1000000000)
assert(math.abs(fix.latitude - (48 + 7.038 / 60)) < 1e-9)
assert(math.abs(fix.longitude - (11 + 31.0 / 60)) < 1e-9)
assert(fix.altitude == 545.4)
assert(math.abs(fix.speed - 22.4 * 1852 / 3600) < 1e-9)
assert(fix.course == 84.4)
assert(fix.pdop == 2.5 and fix.hdop == 1.3 and fix.vdop == 2.1)
assert(fix.satellites_used == 8)
assert(fix.satellites_in_view == 2)
assert(fix.mode == gps.Fix.Mode.fix_3d)

-- the receiver warning epoch has a date and nothing else
assert(tracker:feed(last_gga) == true)
local lost = tracker:fix()
assert(lost.utc ~= nil)
assert(lost.latitude == nil and lost.longitude == nil and lost.altitude == nil)
assert(lost.speed == nil and lost.course == nil and lost.hdop == nil)
assert(lost.satellites_used == nil)
assert(lost.mode == gps.Fix.Mode.none)

tracker:reset()
assert(tracker:fix().utc == nil and tracker:fix().satellites_in_view == nil)

local corrupt = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*00"
for _, err in ipairs({must_raise(tracker.feed, tracker, corrupt), must_raise(gps.parse_sentence, corrupt)}) do
    assert(err.code == sihd.ErrorCode.invalid_argument)
end

local sentence = gps.parse_sentence(gga)
assert(sentence.talker == "GP" and sentence.type == "GGA")
assert(sentence.fields[1] == "123519")
local parsed_gga = gps.parse_gga(sentence)
assert(parsed_gga.time:seconds() == 12 * 3600 + 35 * 60 + 19)
assert(parsed_gga.quality == 1 and parsed_gga.altitude == 545.4)
assert(must_raise(gps.parse_rmc, sentence).code == sihd.ErrorCode.invalid_argument)
assert(must_raise(gps.parse_gga, gps.Sentence()).code == sihd.ErrorCode.invalid_argument)

local parsed_rmc = gps.parse_rmc(gps.parse_sentence(next_rmc))
assert(parsed_rmc.valid == false and parsed_rmc.latitude == nil and parsed_rmc.date ~= nil)
local parsed_gsa = gps.parse_gsa(gps.parse_sentence(gsa))
assert(parsed_gsa.mode == gps.Fix.Mode.fix_3d)
assert(#parsed_gsa.satellites == 5 and parsed_gsa.satellites[1] == 4)
local parsed_gsv = gps.parse_gsv(gps.parse_sentence(gsv))
assert(parsed_gsv.message_count == 1 and parsed_gsv.satellites_in_view == 2)
assert(parsed_gsv.satellites[1].id == 1 and parsed_gsv.satellites[1].snr == 46)
assert(parsed_gsv.satellites[2].snr == nil)
assert(gps.Gsv.Satellite().id == 0)
