name = 'sihd'
version = "0.1.0"
git_url = "https://github.com/mdufaud/sihd.git"

modules_path = "modules"

# files to include into this module (paths relative to site_scons/)
includes = [
    "addon/vcpkg/config.py",
    "addon/distribution.py",
    "addon/extlibs.py",
    "addon/compilation.py",
    "addon/test.py",
]

# mingw gcc-13: libstdc++ tinfo.o clashes with TU comdats of type_info::operator==
windows_static_link = ['-Wl,--allow-multiple-definition']

modules = {
    "pch": {
        "extlibs": ['fmt'],
    },
    "json": {
        "depends": ['pch'],
        "extlibs": ['simdjson'],
        "export-libs": ['simdjson'],
        # emscripten: build with atomics so objects are link-compatible
        "web-flags": ["-pthread"],
        "export-web-flags": ["-pthread"],
    },
    "util": {
        "depends": ['json'],
        "linux-libs": ['pthread'], # bionic has threading in libc
        "windows-libs": ['pthread'],
        "extlibs": ['fmt', 'cli11', 'pcre2'],
        "libs": ['pcre2-8'],
        "export-libs": ['fmt', 'pcre2-8'],
        "android-libs": ['log'],
        "web-flags": [
            "-Wno-deprecated-literal-operator",
            "-Wno-unknown-pragmas",
            "-Wno-deprecated-declarations",
        ],
        "web-link": [
            "-sFORCE_FILESYSTEM",
        ],
        "export-all-flags": True,
    },
    "sys": {
        "depends": ['core'],
        "env": {
            "x11": 0,
            "wayland": 0,
        },
        "linux-extlibs": ['libuuid', 'libcap', 'dbus'],
        "linux-libs": ['dl', 'uuid', 'cap', 'dbus-1'],
        # system dbus keeps its headers under dbus-1.0/ (vcpkg port is flattened); static would pull -lsystemd
        "linux-shared-pkg-configs": ['dbus-1'],
        "android-extlibs": ['libuuid'],
        "android-libs": ['log', 'android', 'uuid'],
        "windows-libs": [
            'rpcrt4',
            'psapi',
            'ssp',
            'ws2_32',
            'gdi32',
            'user32',
            'imagehlp',
            'advapi32',
            'shell32',
            'ole32',
            'uuid',
            'powrprof',
            'wtsapi32',
            'dbghelp',
            # winrt activation for desktop notifications (RoGetActivationFactory, WindowsCreateStringReference)
            'runtimeobject',
            # UrlCreateFromPathW for toast images
            'shlwapi',
            # ! never add libucrt with mingw
        ],
        "export-all-libs": True,
    },
    "core": {
        "depends": ['util'],
    },
    "crypto": {
        "depends": ['sys'],
        "extlibs": ['openssl'],
        "export-libs": ['ssl', 'crypto'],
        "export-windows-libs": ['crypt32', 'bcrypt', 'ws2_32', 'mincore'],
    },
    "curl": {
        # no curl port for web/android
        "exclude-platforms": ["web", "android"],
        "depends": ['util'],
        # openssl/zlib come transitively from the curl port
        "extlibs": ['curl', 'libpsl'],
        # shared libcurl resolves its transitive deps internally; the archive does not
        "linux-libs": ["curl"],
        "linux-static-libs": ["psl", "ssl", "crypto", "z"],
        "export-linux-libs": ["curl"],
        "export-linux-static-libs": ["psl", "ssl", "crypto", "z"],
        "export-windows-static-libs": [
            'curl', 'psl', 'zs', 'winmm', 'advapi32', 'ws2_32', 'iphlpapi', 'secur32',
            'ssl', 'crypto', 'crypt32', 'bcrypt',
        ],
        # order matters: dependencies after dependents
        "windows-static-libs": [
            'curl',
            'psl',
            'zs',
            'winmm',
            'advapi32',
            'ws2_32',
            'iphlpapi',
            'secur32',
            'ssl',      # mingw uses openssl, not schannel
            'crypto',
            'crypt32',
            'bcrypt',
        ],
        "windows-shared-libs": ['curl'],
    },
    "smtp": {
        # pruning curl does not drop its dependents
        "exclude-platforms": ["web", "android"],
        "depends": ['curl'],
        "test-depends": ['net'],
    },
    "net": {
        # emscripten proxies neither poll() nor raw sockets
        "exclude-platforms": ["web"],
        "depends": ['crypto'],
        "windows-libs": ['iphlpapi'],
        "export-windows-libs": ['iphlpapi'],
    },
    "http": {
        # no libwebsockets port for web/android
        "exclude-platforms": ["web", "android"],
        "depends": ['curl', 'net'],
        "extlibs": [
            'libwebsockets',
            'libpsl',
            'zlib',
            'libuv',
            'openssl',
        ],
        "linux-extlibs": ["libcap"],
        "linux-libs": ["websockets", "uv", "cap", "psl"],
        # an .a records no deps: consumers link websockets/uv themselves
        "export-linux-libs": ["websockets", "uv", "psl"],
        "export-windows-static-libs": [
            'websockets_static',
            'psl',
            'pthread',
            'uv',
            'zs',
            'winmm',
            'iphlpapi',
            'userenv',
            'advapi32',
            'user32',
            'dbghelp',
            'ole32',
            'uuid',
            'ssl',
            'crypto',
            'crypt32',
            'bcrypt',
        ],
        # order matters: dependencies after dependents
        "windows-static-libs": [
            'websockets_static', # vcpkg builds libwebsockets_static.a on mingw
            'psl',
            'pthread',
            'uv',
            'zs',
            'winmm',
            'iphlpapi',
            'userenv',
            'advapi32',
            'user32',
            'dbghelp',
            'ole32',
            'uuid',
            'ssl',
            'crypto',
            'crypt32',
            'bcrypt',
        ],
        "windows-shared-libs": ['websockets', 'psl'],
    },
    "mqtt": {
        # emscripten has no raw TCP
        "exclude-platforms": ["web"],
        "depends": ['crypto'],
        "test-depends": ['net'],
        "extlibs": ['mosquitto'],
        "shared-libs": ['mosquitto'],
        # windows builds libmosquitto_common as its own dll, the other targets merge it
        "windows-shared-libs": ['mosquitto_common'],
        "static-libs": ['mosquitto_static'],
        "export-shared-libs": ['mosquitto'],
        "export-windows-shared-libs": ['mosquitto_common'],
        "export-static-libs": ['mosquitto_static'],
    },
    "pcap": {
        "exclude-platforms": ["web"],
        "depends": ['net'],
        "extlibs": ['libpcap'],
        "libs": ['pcap'],
        "parse-configs": [
            "pcap-config --cflags --libs",
        ],
    },
    "zip": {
        "depends": ['sys'],
        "extlibs": ['libzip'],
        "libs": ['zip'],
        "windows-static-libs": [
            'zs',
            'bz2',
            'bcrypt',
        ],
        "web-libs": [
            'z',
            'bz2',
            'crypto',
        ],
        "linux-static-libs": ['z', 'bz2', 'crypto'],
        "export-linux-libs": ['zip'],
        "export-linux-static-libs": ['z', 'bz2', 'crypto'],
        "export-web-libs": ['zip', 'z', 'bz2', 'crypto'],
        "export-windows-static-libs": ['zip', 'zs', 'bz2', 'bcrypt'],
    },
    "zlib": {
        "depends": ['core'],
        "extlibs": ['zlib'],
        "linux-libs": ['z'],
        "android-libs": ['z'],
        "web-libs": ['z'],
        # zlib names its static library zs on windows
        "windows-shared-libs": ['z'],
        "windows-static-libs": ['zs'],
        "export-linux-static-libs": ['z'],
        "export-android-static-libs": ['z'],
        "export-web-libs": ['z'],
        "export-windows-static-libs": ['zs'],
    },
    "tui": {
        "exclude-platforms": ["android"],
        "depends": ['sys'],
        "extlibs": ['ftxui'],
        "libs": ["ftxui-component", "ftxui-dom", "ftxui-screen"],
    },
    "ssh": {
        "exclude-platforms": ["android", "web"],
        "depends": ['sys'],
        "extlibs": ["libssh"],
        "libs": ['ssh'],
        "linux-static-libs": ['ssl', 'crypto'],
        "windows-static-libs": [
            'ssh',
            'pthread',
            'ssl',
            'crypto',
            'crypt32',
            'bcrypt',
            'iphlpapi',
        ],
    },
    "usb": {
        "exclude-platforms": ["web"],
        "depends": ['sys'],
        "extlibs": ['libusb'],
        # cross linux + windows + android: vcpkg libusb
        "cross-libs": ['usb-1.0'],
        "parse-configs": [
            "pkg-config libusb-1.0 --cflags --libs",
        ],
    },
    "bt": {
        "allow-platforms": ["linux", "windows", "android"],
        # RFCOMM and L2CAP channels go through net::Socket
        "depends": ['sys', 'net'],
        # winrt activation (RoInitialize, RoActivateInstance, WindowsCreateString), radios and inquiries, RFCOMM sockets
        "windows-libs": ['runtimeobject', 'bthprops', 'ws2_32'],
        "export-all-libs": True,
        # android.bluetooth callbacks are abstract classes: the shim ships into the APKs linking bt
        "android-java-dirs": ['java'],
    },
    "wifi": {
        "allow-platforms": ["linux", "windows"],
        # wlanapi is loaded at runtime, iphlpapi comes exported by net
        "depends": ['net'],
    },
    "gps": {
        "depends": ['net'],
        "exclude-platforms": ["web"],
    },
    "csv": {
        "depends": ['sys'],
    },
    "imgui": {
        "depends": ['sys'],
        # pulls libGL (no static archive) + dlopen GL loader: can't link static EXCEPT android and web (GLES, SDL3).
        "allow-link-shared": True,
        "android-allow-link-shared": False,
        "web-allow-link-shared": False,
        "extlibs": ['imgui', 'opengl'],
        # libxcrypt: autotools, no windows/web port
        "linux-extlibs": ['ncurses', 'libxcrypt'],
        "libs": ["imgui"],
        "linux-libs": ['glfw', 'SDL3', 'ncursesw'],
        # native linux: system GL; cross linux: vcpkg glfw (imgui loads GL itself)
        "linux-native-libs": ['GL'],
        "linux-cross-libs": ['glfw'],
        "android-libs": ['android', 'EGL', 'GLESv3', 'log'],
        "android-defines": ['IMGUI_IMPL_OPENGL_ES3'],
        "android-pch": False,
        "windows-link": [
            "-mwindows"
        ],
        "windows-libs": [
            "glfw3",
            "opengl32",
            "SDL3",
            "kernel32",
            "user32",
            "winmm",
            "imm32",
            "ole32",
            "oleaut32",
            "version",
            "uuid",
            "advapi32",
            "setupapi",
            "shell32",
            "dinput8",
            "dwmapi",
            "d3d11",
            "d3dcompiler",
            "dxgi",
        ],
        "web-libs": ['SDL3'],
        "web-flags": [
            "-pthread",
            "-Wno-deprecated-literal-operator",
            "-Wno-unknown-pragmas",
            "-Wno-deprecated-declarations",
            "-sDISABLE_EXCEPTION_CATCHING=1",
        ],
        "web-link": [
            "-sUSE_PTHREADS=1",
            "-sPTHREAD_POOL_SIZE=navigator.hardwareConcurrency",
            "-sWASM=1",
            "-sALLOW_MEMORY_GROWTH=1",
        ],
        "web-defines": ["IMGUI_IMPL_OPENGL_ES2"],
    },
}

# conditional modules - activated only if compiled explicitly or by env variable
conditional_modules = {
    "lua": {
        "conditional-env": "lua",
        "extlibs": ['lua', 'luabridge3'],
        "depends": ['util'],
        "conditional-depends": ['sys', 'core', 'json', 'csv', 'zip', 'zlib', 'net', 'wifi', 'gps', 'bt', 'http'],
        "libs": ["lua"],
        "flags": ["-Wno-unused-parameter", "-Wno-unused-but-set-parameter"],
        "pkg-configs": ["lua-5.3", "lua53"],
    },
    "luabin": {
        "conditional-env": "lua",
        "depends": ['lua', 'tui'],
        "extlibs": ['ftxui'],
        "libs": ["lua", "ftxui-component", "ftxui-dom", "ftxui-screen"],
        "flags": ["-Wno-unused-parameter"],
    },
    "py": {
        "conditional-env": "py",
        "allow-platforms": ["linux"],
        "extlibs": ['pybind11', 'python3'],
        "depends": [],
        "conditional-depends": ['sys', 'core', 'zlib', 'net', 'wifi', 'gps', 'bt', 'http'],
        "libs": ["python3.15"],
        "flags": ['-U_FORTIFY_SOURCE', '-Wno-cpp'], # pybind11 requires optimization: FORTIFY breaks -O0
        "clang-flags": ["-Wno-unused-command-line-argument"],
    }
}

cppcheck = {
    "std": "c++23",
    "undefines": ["SIHD_LOGGING_OFF"],
}

# max severity="error" findings tolerated; None = fail on any finding
cppcheck_fail_under = 0

# minimum coverage percent for make covtest; None = no gate
gcov_fail_under = 80
gcov_fail_under_branch = 70

# False drops per-module gtest xml once merged into test/report.xml
test_module_reports = False

# seconds per test binary on non-interactive runs (itest, iasantest...): none takes 2 minutes, even emulated
test_timeout = 120


def __get_python_libname():
    import subprocess
    # python3-config reports the SYSTEM python suffix, we link vcpkg's python
    major_minor = "315"
    try:
        proc = subprocess.Popen("python3-config --extension-suffix",
                                shell=True, stdout=subprocess.PIPE)
        suffix = proc.stdout.read().decode().strip()
        if suffix:
            import re
            suffix = re.sub(r'cpython-\d+', 'cpython-{}'.format(major_minor), suffix)
            return suffix
    except Exception:
        pass
    return ""


def on_build_success(build_modules, builder):
    if "py" not in build_modules:
        return
    # importable by the interpreter only as sihd.cpython-VER-ARCH.so, or plain sihd.so:
    # python3-config describes the host, a cross-built interpreter wants its own ARCH
    python_libname = ".so" if builder.is_cross_building() else __get_python_libname()
    if not python_libname:
        return
    import os
    import glob
    import shutil
    lib_pattern = os.path.join(builder.build_lib_path, "libsihd_py*.so*")
    for lib in glob.glob(lib_pattern):
        pybind11_compliant = lib.replace("libsihd_py", "sihd")
        pybind11_compliant = pybind11_compliant.replace(".so", python_libname)
        shutil.copyfile(lib, pybind11_compliant)
