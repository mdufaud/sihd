#ifndef __SIHD_GPS_LOCATOR_HPP__
#define __SIHD_GPS_LOCATOR_HPP__

#include <optional>
#include <string>

#include <sihd/gps/Fix.hpp>
#include <sihd/util/ABlockingService.hpp>
#include <sihd/util/Configurable.hpp>
#include <sihd/util/Duration.hpp>
#include <sihd/util/Named.hpp>
#include <sihd/util/Observable.hpp>
#include <sihd/util/Waitable.hpp>
#include <sihd/util/build.hpp>

namespace sihd::gps
{

// location service of the system: start() blocks until stop(), observers are notified on each new position
class Locator: public sihd::util::Named,
               public sihd::util::Configurable,
               public sihd::util::ABlockingService,
               public sihd::util::Observable<Locator>
{
    public:
        static constexpr bool supported = sihd::util::build::is_windows;

        Locator(const std::string & name, sihd::util::Node *parent = nullptr);
        virtual ~Locator();

        // both throw std::logic_error while running
        bool set_report_interval(sihd::util::Duration interval);
        bool set_high_accuracy(bool active);

        // last position of the current or last run
        std::optional<Fix> last_fix() const;

    protected:
        bool on_start() override;
        bool on_stop() override;

    private:
        bool _locate();
        void _publish(const Fix & fix);

        mutable sihd::util::Waitable _waitable;
        sihd::util::Duration _report_interval;
        bool _high_accuracy;
        // guarded by _waitable
        std::optional<Fix> _last_fix;
};

} // namespace sihd::gps

#endif
