#include <algorithm>

#include <sihd/gps/NmeaTracker.hpp>

using namespace sihd::util;

namespace sihd::gps
{

Result<bool> NmeaTracker::feed(std::string_view line)
{
    const Result<Sentence> sentence = parse_sentence(line);
    SIHD_UNEXPECTED_RETURN(sentence);
    if (sentence->talker == proprietary_talker)
        return false;

    if (sentence->type == "GGA")
    {
        const Result<Gga> gga = parse_gga(*sentence);
        SIHD_UNEXPECTED_RETURN(gga);
        const bool closed = this->_starts_epoch(gga->time, _epoch.gga.has_value());
        if (closed)
            this->_close_epoch();
        _epoch.gga = *gga;
        return closed;
    }
    if (sentence->type == "RMC")
    {
        const Result<Rmc> rmc = parse_rmc(*sentence);
        SIHD_UNEXPECTED_RETURN(rmc);
        const bool closed = this->_starts_epoch(rmc->time, _epoch.rmc.has_value());
        if (closed)
            this->_close_epoch();
        _epoch.rmc = *rmc;
        return closed;
    }

    // GSA and GSV follow the GGA or RMC of their cycle: ahead of the first one they would count twice
    const bool epoch_opened = _epoch.gga.has_value() || _epoch.rmc.has_value();
    if (sentence->type == "GSA")
    {
        const Result<Gsa> gsa = parse_gsa(*sentence);
        SIHD_UNEXPECTED_RETURN(gsa);
        if (epoch_opened)
            this->_add_gsa(*gsa);
    }
    else if (sentence->type == "GSV")
    {
        const Result<Gsv> gsv = parse_gsv(*sentence);
        SIHD_UNEXPECTED_RETURN(gsv);
        if (!epoch_opened)
            return false;
        for (const Gsv::Satellite & satellite : gsv->satellites)
            _epoch.satellites.emplace(sentence->talker, satellite.id);
        _epoch.has_gsv = true;
    }
    return false;
}

const Fix & NmeaTracker::fix() const
{
    return _fix;
}

void NmeaTracker::reset()
{
    _epoch = {};
    _fix = {};
    _satellites_in_view.reset();
}

bool NmeaTracker::_starts_epoch(const std::optional<Duration> & time, bool type_held) const
{
    if (type_held)
        return true;
    if (_epoch.gga.has_value())
        return _epoch.gga->time != time;
    return _epoch.rmc.has_value() && _epoch.rmc->time != time;
}

void NmeaTracker::_add_gsa(const Gsa & gsa)
{
    Gsa & held = _epoch.gsa;
    if (gsa.mode.has_value())
        held.mode = std::max(held.mode.value_or(Fix::Mode::none), *gsa.mode);
    if (!held.pdop.has_value())
        held.pdop = gsa.pdop;
    if (!held.hdop.has_value())
        held.hdop = gsa.hdop;
    if (!held.vdop.has_value())
        held.vdop = gsa.vdop;
}

void NmeaTracker::_close_epoch()
{
    const Gga gga = _epoch.gga.value_or(Gga {});
    const Rmc rmc = _epoch.rmc.value_or(Rmc {});
    const bool invalidated = gga.quality == 0 || rmc.valid == false;

    Fix fix;
    if (rmc.date.has_value() && rmc.time.has_value())
        fix.utc = *rmc.date + *rmc.time;
    const bool from_gga = gga.latitude.has_value() && gga.longitude.has_value();
    const bool from_rmc = rmc.latitude.has_value() && rmc.longitude.has_value();
    if (!invalidated)
    {
        if (_epoch.gsa.mode.has_value())
            fix.mode = *_epoch.gsa.mode;
        else if (from_gga || from_rmc)
            fix.mode = gga.altitude.has_value() ? Fix::Mode::fix_3d : Fix::Mode::fix_2d;
    }
    if (fix.mode != Fix::Mode::none)
    {
        if (from_gga)
        {
            fix.latitude = gga.latitude;
            fix.longitude = gga.longitude;
        }
        else if (from_rmc)
        {
            fix.latitude = rmc.latitude;
            fix.longitude = rmc.longitude;
        }

        fix.altitude = gga.altitude;
        fix.speed = rmc.speed;
        fix.course = rmc.course;
    }

    fix.pdop = _epoch.gsa.pdop;
    fix.hdop = _epoch.gsa.hdop.has_value() ? _epoch.gsa.hdop : gga.hdop;
    fix.vdop = _epoch.gsa.vdop;
    fix.satellites_used = gga.satellites_used;
    if (_epoch.has_gsv)
        _satellites_in_view = static_cast<uint32_t>(_epoch.satellites.size());
    fix.satellites_in_view = _satellites_in_view;

    _fix = fix;
    _epoch = {};
}

} // namespace sihd::gps
