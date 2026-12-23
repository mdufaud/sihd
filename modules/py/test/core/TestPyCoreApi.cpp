#include <pybind11/embed.h>

#include <iostream>

#include <gtest/gtest.h>

#include <sihd/py/core/PyCoreApi.hpp>
#include <sihd/sys/fs.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/ansi.hpp>
#include <sihd/util/build.hpp>

#include "../DirectorySwitcher.hpp"
#include "../PyInterpreter.hpp"

namespace test
{
SIHD_LOGGER;
using namespace sihd::util;
using namespace sihd::py;
class TestPyCoreApi: public ::testing::Test
{
    protected:
        TestPyCoreApi() { LoggerManager::stream(); }

        virtual ~TestPyCoreApi() { LoggerManager::clear_loggers(); }

        virtual void SetUp() {}

        virtual void TearDown() {}
};

TEST_F(TestPyCoreApi, test_pycore_channel)
{
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();
    EXPECT_NO_THROW(pybind11::eval_file(dir_switcher.old_cwd() + "/test/core/py/test_channel.py"));
}

TEST_F(TestPyCoreApi, test_pycore_devpulsation)
{
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();
    EXPECT_NO_THROW(pybind11::eval_file(dir_switcher.old_cwd() + "/test/core/py/test_devpulsation.py"));
}

TEST_F(TestPyCoreApi, test_pycore_devworker)
{
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();
    EXPECT_NO_THROW(pybind11::eval_file(dir_switcher.old_cwd() + "/test/core/py/test_devworker.py"));
}

TEST_F(TestPyCoreApi, test_pycore_devworkerpool)
{
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();
    EXPECT_NO_THROW(pybind11::eval_file(dir_switcher.old_cwd() + "/test/core/py/test_devworkerpool.py"));
}

TEST_F(TestPyCoreApi, test_pycore_devbatcher)
{
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();
    EXPECT_NO_THROW(pybind11::eval_file(dir_switcher.old_cwd() + "/test/core/py/test_devbatcher.py"));
}

TEST_F(TestPyCoreApi, test_pycore_devstats)
{
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();
    EXPECT_NO_THROW(pybind11::eval_file(dir_switcher.old_cwd() + "/test/core/py/test_devstats.py"));
}

TEST_F(TestPyCoreApi, test_pycore_observer)
{
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();
    EXPECT_NO_THROW(pybind11::eval_file(dir_switcher.old_cwd() + "/test/core/py/test_observer.py"));
}

TEST_F(TestPyCoreApi, test_pycore_observer_threads)
{
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();
    EXPECT_NO_THROW(pybind11::eval_file(dir_switcher.old_cwd() + "/test/core/py/test_observer_threads.py"));
}

TEST_F(TestPyCoreApi, test_pycore_raising_observer_does_not_kill_the_process)
{
#if GTEST_HAS_DEATH_TEST
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();

    EXPECT_EXIT(run_script_and_exit(dir_switcher.old_cwd() + "/test/core/py/test_observer_raise.py"),
                testing::ExitedWithCode(EXIT_SUCCESS),
                "");
#else
    GTEST_SKIP() << "no death test on this platform";
#endif
}

TEST_F(TestPyCoreApi, test_pycore_second_set_observer_replaces_the_first)
{
#if GTEST_HAS_DEATH_TEST
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();

    EXPECT_EXIT(run_script_and_exit(dir_switcher.old_cwd() + "/test/core/py/test_observer_replace.py"),
                testing::ExitedWithCode(EXIT_SUCCESS),
                "");
#else
    GTEST_SKIP() << "no death test on this platform";
#endif
}

TEST_F(TestPyCoreApi, test_pycore_channel_waiter_observes_another_channel)
{
#if GTEST_HAS_DEATH_TEST
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();

    EXPECT_EXIT(run_script_and_exit(dir_switcher.old_cwd() + "/test/core/py/test_channel_waiter_observe.py"),
                testing::ExitedWithCode(EXIT_SUCCESS),
                "");
#else
    GTEST_SKIP() << "no death test on this platform";
#endif
}

TEST_F(TestPyCoreApi, test_pycore_channel_keeps_its_owner_alive)
{
#if GTEST_HAS_DEATH_TEST
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();

    EXPECT_EXIT(run_script_and_exit(dir_switcher.old_cwd() + "/test/core/py/test_owner_lifetime.py"),
                testing::ExitedWithCode(EXIT_SUCCESS),
                "");
#else
    GTEST_SKIP() << "no death test on this platform";
#endif
}

TEST_F(TestPyCoreApi, test_pycore_exit_with_a_registered_observer)
{
    if constexpr (build::is_statically_linked)
        GTEST_SKIP() << "the static destructor order only shows the defect with the shared library";

#if GTEST_HAS_DEATH_TEST
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    DirectorySwitcher dir_switcher(lib_path());
    require_py_environment();

    EXPECT_EXIT(
        {
            bound_child_process();
            pybind11::eval_file(dir_switcher.old_cwd() + "/test/core/py/test_observer_exit.py");
            std::exit(EXIT_SUCCESS);
        },
        testing::ExitedWithCode(EXIT_SUCCESS),
        "");
#else
    GTEST_SKIP() << "no death test on this platform";
#endif
}

} // namespace test
