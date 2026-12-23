#ifndef __SIHD_PY_OWNEDBYSELF_HPP__
#define __SIHD_PY_OWNEDBYSELF_HPP__

#include <pybind11/pybind11.h>

#include <algorithm>

namespace sihd::py
{

// reference_internal for a returned object that may have a python object already: one left by a freed object at the
// same address keeps the owner of the freed one only
struct OwnedBySelf
{
};

} // namespace sihd::py

namespace pybind11::detail
{

template <>
struct process_attribute<sihd::py::OwnedBySelf>: process_attribute_default<sihd::py::OwnedBySelf>
{
        static void init(const sihd::py::OwnedBySelf &, function_record *record)
        {
            record->policy = return_value_policy::reference_internal;
        }

        static void postcall(function_call & call, handle returned)
        {
            const handle self = call.args[0];
            if (returned && PyDict_Check(returned.ptr()))
            {
                for (const auto & [key, value] : reinterpret_borrow<dict>(returned))
                    keep_owner(value, self);
            }
            else
                keep_owner(returned, self);
        }

    private:
        static bool keeps(const internals & state, PyObject *keeper, PyObject *kept)
        {
            const auto it = state.patients.find(keeper);
            return keeper == kept
                   || (it != state.patients.end() && std::ranges::any_of(it->second, [&](PyObject *patient) {
                           return keeps(state, patient, kept);
                       }));
        }

        static void keep_owner(handle returned, handle owner)
        {
            if (!returned || all_type_info(Py_TYPE(returned.ptr())).empty())
                return;
            // the other way round would be a cycle, never freed
            const bool linked = with_internals([&](internals & state) {
                return keeps(state, returned.ptr(), owner.ptr()) || keeps(state, owner.ptr(), returned.ptr());
            });
            if (!linked)
                add_patient(returned.ptr(), owner.ptr());
        }
};

} // namespace pybind11::detail

#endif
