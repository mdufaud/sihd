#ifndef __SIHD_PY_PYINTERPRETER_HPP__
#define __SIHD_PY_PYINTERPRETER_HPP__

#include <pybind11/embed.h>
#include <pybind11/eval.h>

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <test_watchdog.hpp>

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
            // a libpython taken from the vcpkg cache looks for its modules in the tree that compiled it
            if (const char *lib_path = getenv("LIB_PATH"))
            {
                const std::filesystem::path home = std::filesystem::path(lib_path).parent_path() / "extlib";
                if (std::filesystem::exists(
                        home / "lib" / fmt::format("python{}.{}", PY_MAJOR_VERSION, PY_MINOR_VERSION) / "encodings"))
                    setenv("PYTHONHOME", home.c_str(), 0);
            }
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

inline void expect_script_passes_in_child([[maybe_unused]] const std::string & path)
{
#if GTEST_HAS_DEATH_TEST
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    require_py_environment();
    EXPECT_EXIT(run_script_and_exit(path), testing::ExitedWithCode(EXIT_SUCCESS), "");
#else
    GTEST_SKIP() << "no death test on this platform";
#endif
}

} // namespace test

#endif
