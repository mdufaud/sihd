import sihd

gps = sihd.gps


def must_raise(fn, *args):
    try:
        fn(*args)
    except sihd.Error as error:
        return error
    assert(False)


rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W"
gga = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47"
gsa = "$GPGSA,A,3,04,05,,09,12,,,24,,,,,2.5,1.3,2.1"
gsv = "$GPGSV,1,1,02,01,40,083,46,02,17,308,"
next_rmc = "$GPRMC,123520,V,,,,,,,230394,,"
last_gga = "$GPGGA,123521,,,,,0,00,,,M,,M,,"

tracker = gps.NmeaTracker()
assert(tracker.fix().utc is None)
assert(tracker.fix().mode == gps.Fix.Mode.none)
for line in (rmc, gga, gsa, gsv):
    assert(tracker.feed(line) is False)
held = tracker.fix()
assert(tracker.feed(next_rmc) is True)
# a fix is a copy: the next epoch does not change it
assert(held.utc is None)

fix = tracker.fix()
assert(fix.utc.nanoseconds() == 764426119 * 1000000000)
assert(abs(fix.latitude - (48 + 7.038 / 60)) < 1e-9)
assert(abs(fix.longitude - (11 + 31.0 / 60)) < 1e-9)
assert(fix.altitude == 545.4)
assert(abs(fix.speed - 22.4 * 1852 / 3600) < 1e-9)
assert(fix.course == 84.4)
assert((fix.pdop, fix.hdop, fix.vdop) == (2.5, 1.3, 2.1))
assert(fix.satellites_used == 8)
assert(fix.satellites_in_view == 2)
assert(fix.mode == gps.Fix.Mode.fix_3d)

# the receiver warning epoch has a date and nothing else
assert(tracker.feed(last_gga) is True)
lost = tracker.fix()
assert(lost.utc is not None)
assert(lost.latitude is None and lost.longitude is None and lost.altitude is None)
assert(lost.speed is None and lost.course is None and lost.hdop is None)
assert(lost.satellites_used is None)
assert(lost.mode == gps.Fix.Mode.none)

tracker.reset()
assert(tracker.fix().utc is None and tracker.fix().satellites_in_view is None)

corrupt = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*00"
assert(must_raise(tracker.feed, corrupt).code == sihd.ErrorCode.invalid_argument)
assert(must_raise(gps.parse_sentence, corrupt).code == sihd.ErrorCode.invalid_argument)

sentence = gps.parse_sentence(gga)
assert(sentence.talker == "GP" and sentence.type == "GGA")
assert(sentence.fields[0] == "123519")
parsed_gga = gps.parse_gga(sentence)
assert(int(parsed_gga.time) == (12 * 3600 + 35 * 60 + 19) * 1000000000)
assert(parsed_gga.quality == 1 and parsed_gga.altitude == 545.4)
assert(must_raise(gps.parse_rmc, sentence).code == sihd.ErrorCode.invalid_argument)
assert(must_raise(gps.parse_gga, gps.Sentence()).code == sihd.ErrorCode.invalid_argument)

parsed_rmc = gps.parse_rmc(gps.parse_sentence(next_rmc))
assert(parsed_rmc.valid is False and parsed_rmc.latitude is None and parsed_rmc.date is not None)
parsed_gsa = gps.parse_gsa(gps.parse_sentence(gsa))
assert(parsed_gsa.mode == gps.Fix.Mode.fix_3d)
assert(parsed_gsa.satellites == [4, 5, 9, 12, 24])
parsed_gsv = gps.parse_gsv(gps.parse_sentence(gsv))
assert(parsed_gsv.message_count == 1 and parsed_gsv.satellites_in_view == 2)
assert(parsed_gsv.satellites[0].id == 1 and parsed_gsv.satellites[0].snr == 46)
assert(parsed_gsv.satellites[1].snr is None)
assert(gps.Gsv.Satellite().id == 0)
