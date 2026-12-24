import shutil
import subprocess


def generate_test_env(builder):
    env = {
        # Python bindings load the interpreter from the vcpkg extlib dir.
        "PYTHONHOME": builder.build_extlib_path,
        # libcurl resolves its proxy from the environment on every handle: tests
        # talk to local servers and must not be routed through a developer proxy
        "NO_PROXY": "*",
        "no_proxy": "*",
        # the line test::TestWatchdog prints before killing a hung binary: names the test in brief runs
        "TEST_INTERRUPT_PATTERN": r"^(\S+) timed out after \d+s$",
    }
    # sanitizer runtimes must come first in the preload list: umockdev would abort them
    sanitized = builder.build_asan or builder.build_lsan or builder.build_tsan or builder.build_msan
    if builder.build_platform == "linux" and not builder.is_cross_building() and not sanitized:
        env["TEST_WRAPPER_MODULE_sys"] = "umockdev-wrapper"
        env["TEST_WRAPPER_MODULE_usb"] = "umockdev-wrapper"
    return env


def find_umockdev(env):
    builder = env.builder()
    # distributions ship it shared only
    if builder.build_static_libs:
        return {}
    if builder.build_platform != "linux" or builder.is_cross_building() or shutil.which("pkg-config") is None:
        return {}
    # include paths only: a -pthread from --cflags would break the shared pch
    query = subprocess.run(["pkg-config", "--cflags-only-I", "--libs", "umockdev-1.0"], capture_output = True, text = True)
    if query.returncode != 0:
        return {}
    flags = env.ParseFlags(query.stdout)
    return {key: flags[key] for key in ("CPPPATH", "LIBPATH", "LIBS")}
