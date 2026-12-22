"""
Application-specific vcpkg port configuration.

This file contains vcpkg build options that are specific to the ports used
by this project. These are NOT generic build system settings — they control
how individual vcpkg ports are configured (cmake options, compiler workarounds,
cross-linux X11/Wayland packages, etc.).

Imported by app.py to keep port-level vcpkg details separate from the main
module/dependency declarations.
"""

###############################################################################
# vcpkg compiler flags
###############################################################################

# Extra flags injected into VCPKG_C_FLAGS / VCPKG_CXX_FLAGS via overlay triplet.
# clang (llvm-mingw) rejects -Wno-error=<unknown-warning> with a -Wunknown-warning-option
# warning that breaks cmake's flag probes (libpcap C99 check) — GNU-only flags stay out.
vcpkg_cflags = [
    "-Wno-error=incompatible-pointer-types",   # libzip 1.7.3 Win32 API function pointers vs mingw-w64 headers + GCC >= 14
    "-Wno-error=unused-variable",              # libwebsockets v4.5.2 unused 'cname' in context.c on mingw (Windows path not fully valid)
]
vcpkg_cxxflags = []


def configure(app):
    from sbt.core import builder

    if builder.build_machine == "arm32":
        arm32_flags = [f"-D{define}" for define in app.arm32_defines]
        app.vcpkg_cflags = app.vcpkg_cflags + arm32_flags
        app.vcpkg_cxxflags = app.vcpkg_cxxflags + arm32_flags


###############################################################################
# vcpkg per-port cmake configure options
###############################################################################

# Default config for cross-compilation — safe baseline that disables
# system-dependent features. Platform-specific variants below can re-enable them.
vcpkg_cmake_configure_options = {
    "dbus": [
        "-DDBUS_SESSION_SOCKET_DIR=/tmp",
        # dbus 1.16 derives it from the install prefix (vcpkg staging dir): use the spec default
        "-DDBUS_SYSTEM_BUS_DEFAULT_ADDRESS=unix:path=/var/run/dbus/system_bus_socket",
    ],
    # SDL3: disable system-dependent features by default.
    "sdl3": [
        "-DSDL_X11=OFF", "-DSDL_WAYLAND=OFF", "-DSDL_IBUS=OFF",
        "-DSDL_JACK=OFF", "-DSDL_PULSEAUDIO=OFF", "-DSDL_PIPEWIRE=OFF",
        "-DSDL_SNDIO=OFF", "-DSDL_KMSDRM=OFF",
        "-DSDL_OPENGL=OFF", "-DSDL_OPENGLES=OFF",
        "-DSDL_LIBUDEV=OFF", "-DSDL_LIBURING=OFF",
    ],
    # glfw3 enables X11 by default on Linux (REQUIRED) which fails without X11 headers
    "glfw3": ["-DGLFW_BUILD_X11=OFF"],
    # imgui: prevent glfw3.h from including GL/gl.h (imgui has its own GL3 loader)
    "imgui": ["-DCMAKE_CXX_FLAGS_INIT=-DGLFW_INCLUDE_NONE"],
    # its fuzzers do not link against a cross-built shared libzip
    "libzip": ["-DBUILD_OSSFUZZ=OFF"],
}

# Re-enable system features on native Linux (X11/Wayland/etc. from system packages)
vcpkg_cmake_configure_options_linux = {
    "sdl3": [],
    "glfw3": [],
    "imgui": [],
}

# Cross-linux: re-enable X11/Wayland (headers now from vcpkg).
# Audio backends (JACK, PulseAudio...), ibus, udev etc. remain disabled (no vcpkg ports).
vcpkg_cmake_configure_options_cross_linux = {
    "sdl3": [
        # X11: enabled (built from vcpkg). Wayland needs egl.pc, which vcpkg only ships for windows
        "-DSDL_WAYLAND=OFF",
        # OpenGL: enabled (headers from opengl vcpkg package)
        "-DSDL_IBUS=OFF",
        "-DSDL_JACK=OFF", "-DSDL_PULSEAUDIO=OFF", "-DSDL_PIPEWIRE=OFF",
        "-DSDL_SNDIO=OFF", "-DSDL_KMSDRM=OFF",
        "-DSDL_OPENGLES=OFF",
        "-DSDL_LIBUDEV=OFF", "-DSDL_LIBURING=OFF",
        "-DSDL_WAYLAND_LIBDECOR=OFF",  # no vcpkg port for libdecor
        # Pre-set HAVE_XGENERICEVENT: the check_c_source_compiles test fails because
        # static libX11.a needs transitive deps (libxcb, libXau...) for linking, but
        # SDL3's cmake only passes libX11.a. The headers ARE correct.
        "-DHAVE_XGENERICEVENT=1",
    ],
    "glfw3": [],  # X11 from vcpkg, use GLFW defaults (X11=ON)
    "imgui": ["-DCMAKE_CXX_FLAGS_INIT=-DGLFW_INCLUDE_NONE"],
}

# Windows (mingw cross-compilation from Linux):
# curl 7.87.0 cmake check_c_source_runs for ioctlsocket/FIONBIO fails because
# the test binary can't execute on the host. Pre-set the result.
# NOTE: uses _windows (not _cross_windows) because is_cross_building() returns False
# for x86_64-linux → x86_64-windows (same machine + libc, different platform).
vcpkg_cmake_configure_options_windows = {
    "curl": [
        "-DHAVE_IOCTLSOCKET_FIONBIO=ON",
    ],
}

# Emscripten/web: SDL3 via emscripten port system, imgui uses OpenGL ES2
vcpkg_cmake_configure_options_web = {
    "sdl3": [
        "-DSDL_X11=OFF", "-DSDL_WAYLAND=OFF", "-DSDL_IBUS=OFF",
        "-DSDL_JACK=OFF", "-DSDL_PULSEAUDIO=OFF", "-DSDL_PIPEWIRE=OFF",
        "-DSDL_SNDIO=OFF", "-DSDL_KMSDRM=OFF",
        "-DSDL_OPENGLES=ON",
        "-DSDL_LIBUDEV=OFF", "-DSDL_LIBURING=OFF",
    ],
    "imgui": ["-DCMAKE_CXX_FLAGS_INIT=-DIMGUI_IMPL_OPENGL_ES2"],
}

# Also provide cross_web variant (emscripten is cross-compilation: wasm32 != x86_64)
vcpkg_cmake_configure_options_cross_web = {
    "sdl3": [
        "-DSDL_X11=OFF", "-DSDL_WAYLAND=OFF", "-DSDL_IBUS=OFF",
        "-DSDL_JACK=OFF", "-DSDL_PULSEAUDIO=OFF", "-DSDL_PIPEWIRE=OFF",
        "-DSDL_SNDIO=OFF", "-DSDL_KMSDRM=OFF",
        "-DSDL_OPENGLES=ON",
        "-DSDL_LIBUDEV=OFF", "-DSDL_LIBURING=OFF",
    ],
    "imgui": ["-DCMAKE_CXX_FLAGS_INIT=-DIMGUI_IMPL_OPENGL_ES2"],
}

###############################################################################
# vcpkg default-features control
###############################################################################

# Libraries whose default-features should be disabled in vcpkg manifest (cross-compilation only).
# Only explicitly listed features from extlibs_features will be used.
vcpkg_no_default_features = [
    "dbus",    # systemd default pulls libsystemd which doesn't build on musl (glibc printf.h)
    "libusb",  # udev default requires libudev headers (no vcpkg port for libudev exists)
]

# Native builds too: usb names devices with its own hwdb.bin parser, so libusb needs no libudev
vcpkg_no_default_features_native = [
    "libusb",
]

# Force-add the libs above only when an extlib that pulls them is in the build, else a
# cross build of unrelated modules drags in e.g. libusb (fails on riscv64-musl).
#   no entry -> always (legacy). [] -> never. [requirer,...] -> only if a requirer present.
vcpkg_no_default_features_requires = {
    "dbus": [],             # always a direct extlib (sys module); never a hidden transitive
    "libusb": [],           # always a direct extlib (usb module); never a hidden transitive
}

###############################################################################
# Cross-linux display packages
###############################################################################

# Additional vcpkg packages needed only for cross-linux builds.
# On native Linux, X11/Wayland come from system packages.
# On cross-Linux (aarch64, riscv64, arm32...), vcpkg builds them from source
# using X_VCPKG_FORCE_VCPKG_X_LIBRARIES and X_VCPKG_FORCE_VCPKG_WAYLAND_LIBRARIES.
vcpkg_cross_linux_extlibs = {
    # X11 core + extensions
    "libx11": "",       # core X11 (transitive: xcb, xproto, xtrans, libxau, libxdmcp, xorg-macros)
    "libxext": "",      # X11 extension library (Xshape, Xshm...)
    "libxi": "",        # X Input extension (gamepad, touch...)
    "libxinerama": "",  # multi-monitor support
    "libxcursor": "",   # cursor management (needed by GLFW3, dlopen'd at runtime)
    "libxrandr": "",    # resolution/rotation (transitive: libxrender, libxfixes)
    "libxtst": "",
    "libxkbcommon": "", # keyboard handling (needed by both X11 and Wayland)
    # Wayland
    "wayland": "",            # core Wayland (requires force-build for cross)
    "wayland-protocols": "",  # Wayland protocol extensions (requires force-build for cross)
    # ncurses (wide-char): imgui ncurses TUI backend, built from source via overlay-port
    "ncurses": "",
}

vcpkg_cross_linux_extlibs_features = {
    "wayland": ["force-build"],
    "wayland-protocols": ["force-build"],
}
