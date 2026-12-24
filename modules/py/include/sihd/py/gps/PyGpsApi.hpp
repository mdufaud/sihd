#ifndef __SIHD_PY_PYGPSAPI_HPP__
#define __SIHD_PY_PYGPSAPI_HPP__

#include <sihd/py/PyApi.hpp>

namespace sihd::py
{

class PyGpsApi
{
    public:
        static void add_gps_api(PyApi::PyModule & pymodule);

    private:
        ~PyGpsApi() = default;
};

} // namespace sihd::py

#endif
