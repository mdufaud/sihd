#include <initguid.h>
#include <windows.h>

// mingw-w64 declares IReference<boolean> beside IReference<BYTE>, the same type in C++
#define ____FIReference_1_boolean_INTERFACE_DEFINED__

#include <roapi.h>

#include <atomic>
#include <optional>
#include <stdexcept>
#include <vector>
#include <windows.devices.geolocation.h>

#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>

#include <sihd/gps/Locator.hpp>
#include <sihd/sys/os.hpp>
#include <sihd/sys/windows/ComInit.hpp>
#include <sihd/util/Clocks.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/str.hpp>
#include <sihd/util/time.hpp>

#include "../LocationReading.hpp"

using namespace sihd::util;

namespace sihd::gps
{

SIHD_LOGGER;

namespace
{

using namespace ABI::Windows::Devices::Geolocation;
using Microsoft::WRL::ComPtr;
using PositionEventHandler = ABI::Windows::Foundation::ITypedEventHandler<Geolocator *, PositionChangedEventArgs *>;
using StatusEventHandler = ABI::Windows::Foundation::ITypedEventHandler<Geolocator *, StatusChangedEventArgs *>;

// longest wait for the service to tell whether it lets this run happen
const Duration settle_timeout(time::seconds(5));

// what the handlers push to the thread of start(), guarded by its waitable
struct Inbox
{
        std::vector<LocationReading> readings;
        std::optional<PositionStatus> status;
        bool changed = false;
};

std::optional<double> read_nullable(ABI::Windows::Foundation::IReference<DOUBLE> *reference)
{
    DOUBLE value = 0.0;
    if (reference == nullptr || FAILED(reference->get_Value(&value)))
        return std::nullopt;
    return value;
}

std::optional<LocationReading> read_position(IPositionChangedEventArgs *args)
{
    ComPtr<IGeoposition> position;
    ComPtr<IGeocoordinate> coordinate;
    LocationReading reading;
    ABI::Windows::Foundation::DateTime timestamp {};
    if (FAILED(args->get_Position(&position)) || FAILED(position->get_Coordinate(&coordinate))
        || FAILED(coordinate->get_Latitude(&reading.latitude)) || FAILED(coordinate->get_Longitude(&reading.longitude))
        || FAILED(coordinate->get_Timestamp(&timestamp)))
        return std::nullopt;
    reading.ticks = timestamp.UniversalTime;

    ComPtr<ABI::Windows::Foundation::IReference<DOUBLE>> altitude;
    ComPtr<ABI::Windows::Foundation::IReference<DOUBLE>> speed;
    ComPtr<ABI::Windows::Foundation::IReference<DOUBLE>> heading;
    if (SUCCEEDED(coordinate->get_Altitude(&altitude)))
        reading.altitude = read_nullable(altitude.Get());
    if (SUCCEEDED(coordinate->get_Speed(&speed)))
        reading.speed = read_nullable(speed.Get());
    if (SUCCEEDED(coordinate->get_Heading(&heading)))
        reading.heading = read_nullable(heading.Get());
    return reading;
}

// lives on the stack of start(): a dispatch in flight holds a reference
template <typename Interface, typename Args>
class Handler: public Interface
{
    public:
        Handler(Waitable & waitable, Inbox & inbox): _waitable(waitable), _inbox(inbox), _references(1) {}

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **object) override
        {
            if (riid == IID_IUnknown || riid == IID_IAgileObject || riid == __uuidof(Interface))
            {
                *object = this;
                this->AddRef();
                return S_OK;
            }
            *object = nullptr;
            return E_NOINTERFACE;
        }

        ULONG STDMETHODCALLTYPE AddRef() override { return ++_references; }

        ULONG STDMETHODCALLTYPE Release() override
        {
            // start() may destroy this handler as soon as the count drops: no member access after it
            Waitable & waitable = _waitable;
            ULONG references = 0;
            {
                auto lock = waitable.guard();
                references = --_references;
            }
            waitable.notify_all();
            return references;
        }

        HRESULT STDMETHODCALLTYPE Invoke(IGeolocator *, Args *args) override
        {
            this->_receive(args);
            _waitable.notify_all();
            return S_OK;
        }

        // start() owns one reference: the others belong to the geolocator or to a dispatch in flight
        bool released_by_others() const { return _references.load() == 1; }

    private:
        void _receive(IPositionChangedEventArgs *args)
        {
            std::optional<LocationReading> reading = read_position(args);
            if (!reading)
            {
                SIHD_LOG(debug, "Locator: unreadable position");
                return;
            }
            auto lock = _waitable.guard();
            _inbox.readings.push_back(*reading);
            _inbox.changed = true;
        }

        void _receive(IStatusChangedEventArgs *args)
        {
            PositionStatus status {};
            if (FAILED(args->get_Status(&status)))
                return;
            auto lock = _waitable.guard();
            _inbox.status = status;
            _inbox.changed = true;
        }

        Waitable & _waitable;
        Inbox & _inbox;
        std::atomic<ULONG> _references;
};

void log_failure(const char *what, HRESULT hr)
{
    // FormatMessage ends its text with a line break and knows none for many winrt codes
    const std::string text = sihd::sys::os::error_str(static_cast<int>(hr));
    SIHD_LOG(error, "Locator: {}: {} (0x{:08x})", what, str::trim(text), static_cast<ULONG>(hr));
}

ComPtr<IGeolocator> activate_geolocator(Duration report_interval, bool high_accuracy)
{
    ComPtr<IInspectable> inspectable;
    ComPtr<IGeolocator> geolocator;
    HRESULT hr = RoActivateInstance(
        Microsoft::WRL::Wrappers::HStringReference(RuntimeClass_Windows_Devices_Geolocation_Geolocator).Get(),
        &inspectable);
    if (SUCCEEDED(hr))
        hr = inspectable.As(&geolocator);
    if (SUCCEEDED(hr))
        hr = geolocator->put_ReportInterval(static_cast<UINT32>(report_interval.milliseconds_int()));
    if (SUCCEEDED(hr))
        hr = geolocator->put_DesiredAccuracy(high_accuracy ? PositionAccuracy_High : PositionAccuracy_Default);
    if (FAILED(hr))
    {
        log_failure("no system geolocation", hr);
        return nullptr;
    }
    return geolocator;
}

bool is_refused(const std::optional<PositionStatus> & status)
{
    return status == PositionStatus_Disabled || status == PositionStatus_NotAvailable;
}

bool is_settled(const std::optional<PositionStatus> & status)
{
    return status == PositionStatus_Ready || status == PositionStatus_NoData;
}

} // namespace

bool Locator::_locate()
{
    std::optional<sihd::sys::windows_::ComInit> com;
    try
    {
        com.emplace(sihd::sys::windows_::ComInit::Threading::multithreaded);
    }
    catch (const std::runtime_error & error)
    {
        SIHD_LOG(error, "Locator: {}", error.what());
        return false;
    }

    Inbox inbox;
    Handler<PositionEventHandler, IPositionChangedEventArgs> position_handler(_waitable, inbox);
    Handler<StatusEventHandler, IStatusChangedEventArgs> status_handler(_waitable, inbox);
    ComPtr<IGeolocator> geolocator = activate_geolocator(_report_interval, _high_accuracy);
    if (geolocator == nullptr)
        return false;

    EventRegistrationToken position_token {};
    EventRegistrationToken status_token {};
    bool status_added = false;
    bool position_added = false;
    HRESULT hr = geolocator->add_StatusChanged(&status_handler, &status_token);
    if (SUCCEEDED(hr))
    {
        status_added = true;
        hr = geolocator->add_PositionChanged(&position_handler, &position_token);
        position_added = SUCCEEDED(hr);
    }
    PositionStatus initial_status {};
    if (SUCCEEDED(hr))
        hr = geolocator->get_LocationStatus(&initial_status);

    bool located = SUCCEEDED(hr);
    if (located)
    {
        auto lock = _waitable.guard();
        // a StatusChanged already received is newer
        if (!inbox.status)
        {
            inbox.status = initial_status;
            inbox.changed = true;
        }
    }
    else
        log_failure("location refused", hr);

    const SteadyClock clock;
    const Timestamp settle_deadline = clock.now() + settle_timeout;
    bool ready = false;
    while (located)
    {
        std::vector<LocationReading> readings;
        std::optional<PositionStatus> status;
        {
            const Duration left = std::max(Duration(settle_deadline - clock.now()), Duration(0));
            auto lock = ready
                            ? _waitable.wait_guard(
                                  [this, &inbox] { return this->service_stop_requested() || inbox.changed; })
                            : std::move(_waitable
                                            .wait_for_guard(left,
                                                            [this, &inbox] {
                                                                return this->service_stop_requested() || inbox.changed;
                                                            })
                                            .lock);
            readings.swap(inbox.readings);
            status = inbox.status;
            inbox.changed = false;
        }
        if (this->service_stop_requested())
            break;

        if (is_refused(status))
        {
            SIHD_LOG(error, "Locator: location is turned off or refused by the user or the system");
            located = false;
            break;
        }
        if (!ready && (is_settled(status) || !readings.empty() || clock.now() >= settle_deadline))
        {
            ready = true;
            this->service_set_ready();
        }
        for (const LocationReading & reading : readings)
            this->_publish(to_fix(reading));
    }

    if (position_added && FAILED(geolocator->remove_PositionChanged(position_token)))
        SIHD_LOG(warning, "Locator: could not remove the position handler");
    if (status_added && FAILED(geolocator->remove_StatusChanged(status_token)))
        SIHD_LOG(warning, "Locator: could not remove the status handler");
    geolocator.Reset();
    _waitable.wait([&position_handler, &status_handler] {
        return position_handler.released_by_others() && status_handler.released_by_others();
    });
    return located;
}

} // namespace sihd::gps
