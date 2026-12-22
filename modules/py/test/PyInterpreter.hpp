#ifndef __SIHD_PY_PYINTERPRETER_HPP__
#define __SIHD_PY_PYINTERPRETER_HPP__

#include <pybind11/embed.h>
#include <pybind11/eval.h>

#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <sihd/util/build.hpp>

extern "C" PyObject *PyInit_sihd();

namespace test
{

// one interpreter per binary: pybind11 cannot re-initialize after finalize
class __attribute__((visibility("hidden"))) PyEnvironment: public ::testing::Environment
{
    public:
        void SetUp() override
        {
            // a static build has no sihd.so to import
            if constexpr (sihd::util::build::is_statically_linked)
                PyImport_AppendInittab("sihd", PyInit_sihd);
            _interpreter = std::make_unique<pybind11::scoped_interpreter>();
        }

        void TearDown() override { _interpreter.reset(); }

    private:
        std::unique_ptr<pybind11::scoped_interpreter> _interpreter;
};

inline const int py_env_registered = [] {
    ::testing::AddGlobalTestEnvironment(new PyEnvironment());
    return 0;
}();

inline void require_py_environment()
{
    (void)py_env_registered;
}

inline void bound_child_process(std::chrono::seconds limit = std::chrono::seconds(10))
{
    std::thread([limit] {
        std::this_thread::sleep_for(limit);
        std::_Exit(2);
    }).detach();
}

[[noreturn]] inline void run_script_and_exit(const std::string & path)
{
    bound_child_process();
    bool passed = true;
    try
    {
        pybind11::eval_file(path);
    }
    catch (const pybind11::error_already_set & error)
    {
        fmt::print(stderr, "{}\n", error.what());
        passed = false;
    }
    std::_Exit(passed ? EXIT_SUCCESS : EXIT_FAILURE);
}

} // namespace test

#endif
