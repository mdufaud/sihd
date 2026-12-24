#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <sihd/core/Device.hpp>
#include <sihd/gps/DevGpsd.hpp>
#include <sihd/gps/DevLocator.hpp>
#include <sihd/gps/DevNmea.hpp>
#include <sihd/gps/NmeaTracker.hpp>
#include <sihd/gps/nmea.hpp>
#include <sihd/py/gps/PyGpsApi.hpp>
#include <sihd/util/Node.hpp>
#include <sihd/util/SmartNodePtr.hpp>

#include "../checked.hpp"
#include "../expected_caster.hpp"

namespace sihd::py
{

using namespace sihd::util;
using namespace sihd::gps;
using sihd::core::Device;

namespace
{

void bind_fix(pybind11::module & gps_module)
{
    pybind11::class_<Fix> fix(gps_module, "Fix");
    pybind11::enum_<Fix::Mode>(fix, "Mode")
        .value("none", Fix::Mode::none)
        .value("fix_2d", Fix::Mode::fix_2d)
        .value("fix_3d", Fix::Mode::fix_3d);
    fix.def(pybind11::init<>())
        .def_readonly("utc", &Fix::utc)
        .def_readonly("latitude", &Fix::latitude)
        .def_readonly("longitude", &Fix::longitude)
        .def_readonly("altitude", &Fix::altitude)
        .def_readonly("speed", &Fix::speed)
        .def_readonly("course", &Fix::course)
        .def_readonly("pdop", &Fix::pdop)
        .def_readonly("hdop", &Fix::hdop)
        .def_readonly("vdop", &Fix::vdop)
        .def_readonly("satellites_used", &Fix::satellites_used)
        .def_readonly("satellites_in_view", &Fix::satellites_in_view)
        .def_readonly("mode", &Fix::mode);
}

void bind_nmea(pybind11::module & gps_module)
{
    pybind11::class_<Sentence>(gps_module, "Sentence")
        .def(pybind11::init<>())
        .def_readonly("talker", &Sentence::talker)
        .def_readonly("type", &Sentence::type)
        .def_readonly("fields", &Sentence::fields);
    pybind11::class_<Gga>(gps_module, "Gga")
        .def(pybind11::init<>())
        .def_readonly("time", &Gga::time)
        .def_readonly("latitude", &Gga::latitude)
        .def_readonly("longitude", &Gga::longitude)
        .def_readonly("quality", &Gga::quality)
        .def_readonly("satellites_used", &Gga::satellites_used)
        .def_readonly("hdop", &Gga::hdop)
        .def_readonly("altitude", &Gga::altitude);
    pybind11::class_<Rmc>(gps_module, "Rmc")
        .def(pybind11::init<>())
        .def_readonly("time", &Rmc::time)
        .def_readonly("valid", &Rmc::valid)
        .def_readonly("latitude", &Rmc::latitude)
        .def_readonly("longitude", &Rmc::longitude)
        .def_readonly("speed", &Rmc::speed)
        .def_readonly("course", &Rmc::course)
        .def_readonly("date", &Rmc::date);
    pybind11::class_<Gsa>(gps_module, "Gsa")
        .def(pybind11::init<>())
        .def_readonly("mode", &Gsa::mode)
        .def_readonly("satellites", &Gsa::satellites)
        .def_readonly("pdop", &Gsa::pdop)
        .def_readonly("hdop", &Gsa::hdop)
        .def_readonly("vdop", &Gsa::vdop);
    pybind11::class_<Gsv> gsv(gps_module, "Gsv");
    pybind11::class_<Gsv::Satellite>(gsv, "Satellite")
        .def(pybind11::init<>())
        .def_readonly("id", &Gsv::Satellite::id)
        .def_readonly("elevation", &Gsv::Satellite::elevation)
        .def_readonly("azimuth", &Gsv::Satellite::azimuth)
        .def_readonly("snr", &Gsv::Satellite::snr);
    gsv.def(pybind11::init<>())
        .def_readonly("message_count", &Gsv::message_count)
        .def_readonly("message_number", &Gsv::message_number)
        .def_readonly("satellites_in_view", &Gsv::satellites_in_view)
        .def_readonly("satellites", &Gsv::satellites);

    gps_module.def("parse_sentence", &parse_sentence);
    gps_module.def("parse_gga", &parse_gga);
    gps_module.def("parse_rmc", &parse_rmc);
    gps_module.def("parse_gsa", &parse_gsa);
    gps_module.def("parse_gsv", &parse_gsv);

    pybind11::class_<NmeaTracker>(gps_module, "NmeaTracker")
        .def(pybind11::init<>())
        .def("feed", &NmeaTracker::feed)
        .def("fix", &NmeaTracker::fix, pybind11::return_value_policy::copy)
        .def("reset", &NmeaTracker::reset);
}

void bind_devices(pybind11::module & gps_module)
{
    pybind11::class_<DevNmea, Device, SmartNodePtr<DevNmea>>(gps_module, "DevNmea")
        .def(pybind11::init<const std::string &, Node *>(), pybind11::keep_alive<1, 3>())
        .def(pybind11::init<const std::string &>())
        .def("set_buffer_capacity", &DevNmea::set_buffer_capacity);

    pybind11::class_<DevGpsd, sihd::net::DevTcpClient, SmartNodePtr<DevGpsd>>(gps_module, "DevGpsd")
        .def(pybind11::init<const std::string &, Node *>(), pybind11::keep_alive<1, 3>())
        .def(pybind11::init<const std::string &>())
        .def("set_device", checked<&DevGpsd::set_device>);

    pybind11::class_<DevLocator, Device, SmartNodePtr<DevLocator>>(gps_module, "DevLocator")
        .def(pybind11::init<const std::string &, Node *>(), pybind11::keep_alive<1, 3>())
        .def(pybind11::init<const std::string &>())
        .def("set_report_interval", checked<&DevLocator::set_report_interval>)
        .def("set_high_accuracy", checked<&DevLocator::set_high_accuracy>);
}

void __attribute__((constructor)) premain()
{
    PyApi::add_api("sihd_gps", &PyGpsApi::add_gps_api);
}

} // namespace

void PyGpsApi::add_gps_api(PyApi::PyModule & pymodule)
{
    if (pymodule.load("sihd_util") == false || pymodule.load("sihd_core") == false
        || pymodule.load("sihd_net") == false)
        return;
    pybind11::module m_gps = pymodule.module().def_submodule("gps", "sihd::gps");

    bind_fix(m_gps);
    bind_nmea(m_gps);
    bind_devices(m_gps);
}

} // namespace sihd::py
