###############################################################################
# external libs
###############################################################################

extlibs = {
    # unit test
    "gtest": "1.18.0",
    # benchmarks
    "benchmark": "1.10.0",
    # json parsing
    "simdjson": "4.6.4",
    # util
    "cli11": "2.6.1",
    "fmt": "12.2.1",
    "pcre2": "10.50",
    "libuuid": "1.0.3#17",
    # http
    "libwebsockets": "4.5.8#1",
    "curl": "8.24.0",
    "libpsl": "0.21.5#1",
    "openssl": "3.5.10",
    "libssh": "0.12.2#1",
    "libcap": "2.78",
    "libuv": "1.53.0",
    "zlib": "1.4",
    # mqtt
    "mosquitto": "2.1.4",
    # pcap
    "libpcap": "1.10.7",
    # usb
    "libusb": "1.0.30",
    # gui
    "opengl": "",  # provides GL/gl.h headers for cross-compilation (via opengl-registry)
    "ftxui": "6.1.9",
    "imgui": "1.93.0",
    "ncurses": "6.5#3", # ncursesw
    "libxcrypt": "4.5.2", # fixes a compilation issue with imgui
    # bindings
    "pybind11": "3.1.0",
    # compressing utility
    "libzip": "1.11.4",
    # other
    "libjpeg": "9d",
    "lua": "5.3.5-5",
    "luabridge3": "3.0-rc12",
    # sys (linux)
    "dbus": "1.16.6",
}

# glfw needs: libxi-dev libxinerama-dev libxcursor-dev xorg libglu1-mesa pkg-config
extlibs_features = {
    # without the public suffix list a site can set a cookie for all of co.uk
    "curl": ["psl"],
    "imgui": ["glfw-binding", "opengl3-binding", "sdl3-binding"],
}

# libusb stays without its udev feature: usb names devices through its own hwdb.bin parser
extlibs_features_linux = {}

extlibs_features_windows = {
    "curl": ["psl"],
    "imgui": ["glfw-binding", "opengl3-binding", "sdl3-binding", "win32-binding", "dx11-binding"],
}

extlibs_features_android = {
    "imgui": ["android-binding", "opengl3-binding"],
}

extlibs_features_web = {
    "imgui": ["sdl3-binding", "opengl3-binding"],
}

# on windows some libs are not available through vcpkg
extlibs_skip_windows = [
    "dbus",
    "libcap",
]

# on web: those libs don't compile properly with emscripten threading
extlibs_skip_web = [
    "openssl",
    "libwebsockets",
    "libuv",
    "curl",
    "libpsl",
    "libssh",
    "libpcap",
    "libusb",
    "libxcrypt",
    "opengl",
    "glfw3",
    "dbus",
    "libcap",
]

# on android: libs that are linux-only or not relevant
extlibs_skip_android = [
    "dbus",
    "libcap",
    "libwebsockets",
    "curl",
    "libpsl",
    "libssh",
    "libxcrypt",
    "ftxui",
    "opengl",
    "glfw3",
]

vcpkg_baseline = "e5b8334524e0db40b23cd27094c0501812908b0f"

# Declarative overlays over stock vcpkg ports (replaces hand-written overlay-ports/).
# Schema: patches / remove_patches / manifest / files / recipe_patches (see sbt/vcpkg/patches.py).
vcpkg_ports = {
    "dbus": {
        "patches": ["patches/dbus/static-library.patch", "patches/dbus/flat-headers.patch"],
        "remove_patches": ["session-socket-dir.diff"],
        "manifest": {"default-features": []},
        "recipe_patches": ["patches/dbus/recipe.patch", "patches/dbus/static-linkage.patch"],
    },
    "libwebsockets": {
        "patches": [
            "patches/libwebsockets/mingw-pthreads.patch",
            "patches/libwebsockets/fix-smp-event-pipes.patch",
            "patches/libwebsockets/fix-proxy-port.patch",
            "patches/libwebsockets/fix-openssl-cleanup.patch",
        ],
        "recipe_patches": ["patches/libwebsockets/recipe.patch"],
    },
    "cli11": {
        # header-only like the distro packages, so a system cli11 links the same way
        "manifest": {"version": "2.6.1"},
        "recipe_patches": ["patches/cli11/recipe.patch"],
    },
    "ncurses": {
        "recipe_patches": ["patches/ncurses/recipe.patch"],
    },
    "python3": {
        "files": {"files/python3/0012-force-disable-modules.patch": "0012-force-disable-modules.patch"},
        "recipe_patches": ["patches/python3/recipe.patch"],
    },
    "lua": {
        "files": {
            "files/lua/CONTROL": "CONTROL",
            "files/lua/COPYRIGHT": "COPYRIGHT",
            "files/lua/vcpkg-cmake-wrapper.cmake.in": "vcpkg-cmake-wrapper.cmake.in",
        },
        "recipe_patches": ["patches/lua/recipe.patch"],
    },
    "libxslt": {
        # pulled target-side by libx11; lld (zig triplets) errors on the
        # version-script symbols LIBXSLT_WITH_DEBUGGER=OFF compiles out
        "recipe_patches": ["patches/libxslt/recipe.patch"],
    },
    "libpsl": {
        # hosts come punycoded: no idn runtime, icu alone would weigh more than the module
        "manifest": {"default-features": []},
        "recipe_patches": ["patches/libpsl/recipe.patch"],
    },
    "curl": {
        # zig triplets: the HAVE_LIBSOCKET probe false-positives (test exe links static)
        # and the real shared link dies on libsocket, which no linux target ships
        "recipe_patches": ["patches/curl/recipe.patch"],
    },
    "libssh": {
        # zig only: fresh gcc builds under cmake 4.4.3 regress (ProxyCommand probe)
        "compilers": ["zig"],
        "recipe_patches": ["patches/libssh/recipe.patch"],
    },
    "libzip": {
        # zig only: fresh gcc builds under cmake 4.4.3 regress (arm64-dynamic shared link)
        "compilers": ["zig"],
        "recipe_patches": ["patches/libzip/recipe.patch"],
    },
    "mosquitto": {
        # the registry stops at 2.0.22
        "patches": [
            "patches/mosquitto/mingw-pthreads.patch",
            "patches/mosquitto/static-libraries.patch",
            "patches/mosquitto/reconnect-state.patch",
        ],
        "remove_patches": ["linkage-and-export.diff"],
        "manifest": {
            "version": "2.1.4",
            "port-version": 0,
            "dependencies": [
                "cjson",
                "openssl",
                "pthreads",
                "uthash",
                {"name": "vcpkg-cmake", "host": True},
                {"name": "vcpkg-cmake-config", "host": True},
            ],
        },
        "recipe_patches": ["patches/mosquitto/recipe.patch"],
    },
    # glfw3/sdl3 probe X11/Wayland headers with cmake FindX11 at configure time
    # without declaring them all: on cross-linux the two-phase foundation install can
    # be torn down mid-plan before they configure. Declaring the deps here pins
    # the ordering in vcpkg's graph (no-op ports on native linux).
    "glfw3": {
        "recipe_patches": ["patches/glfw3/recipe.patch"],
    },
    "sdl3": {
        # imgui needs windows and input only: the stock defaults also build the audio, udev and io_uring backends
        "manifest": {
            "default-features": [
                {"name": "wayland", "platform": "linux"},
                {"name": "x11", "platform": "linux"},
            ],
        },
        "recipe_patches": ["patches/sdl3/recipe.patch"],
    },
}
