#ifndef __SIHD_GPS_NMEATRACKER_HPP__
#define __SIHD_GPS_NMEATRACKER_HPP__

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include <sihd/gps/Fix.hpp>
#include <sihd/gps/nmea.hpp>
#include <sihd/util/Result.hpp>

namespace sihd::gps
{

class NmeaTracker
{
    public:
        // true when an epoch closed: the fix is published when the next one starts, one report period late
        sihd::util::Result<bool> feed(std::string_view line);
        // last closed epoch
        const Fix & fix() const;
        void reset();

    private:
        struct Epoch
        {
                std::optional<Gga> gga;
                std::optional<Rmc> rmc;
                // best mode and first DOPs of the GSA sentences
                Gsa gsa;
                // (talker, satellite id): a satellite repeated for several signals counts once
                std::set<std::pair<std::string, uint16_t>> satellites;
                bool has_gsv = false;
        };

        bool _starts_epoch(const std::optional<sihd::util::Duration> & time, bool type_held) const;
        void _close_epoch();
        void _add_gsa(const Gsa & gsa);

        Epoch _epoch;
        Fix _fix;
        std::optional<uint32_t> _satellites_in_view;
};

} // namespace sihd::gps

#endif
