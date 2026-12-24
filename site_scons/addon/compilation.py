import re
import sys

###############################################################################
# compilation
###############################################################################

## general compilation parameters

flags = ['-Wall', '-Wextra', '-pipe', '-fPIC']
cxx_flags = ['-std=c++23']
static_defines = ['SIHD_STATIC']

# out-of-line atomics: 64-bit atomics on armv7, sub-word on riscv
# arch-wide link requirement (ABI), applied globally via machine option
arm32_libs = ['atomic']
riscv64_libs = ['atomic']
riscv32_libs = ['atomic']
# Python.h forces the first on 32-bit: rlim_t and off_t must match across libs and bindings,
# and readdir hits EOVERFLOW on 64-bit inodes without it. The second moves time_t past 2038.
# vcpkg/config.py passes them to the ports: pcap_pkthdr and libusb take a struct timeval
arm32_defines = ['_FILE_OFFSET_BITS=64', '_TIME_BITS=64']
arm64_flags = ['-mbranch-protection=standard']

## mode specifics
modes = ["debug", "fast", "size", "release"]

_default_flags = [
    "-D_FORTIFY_SOURCE=3",
]

mode_debug_flags = _default_flags + ["-g", "-Og"]
mode_fast_flags = ["-O0"]
mode_size_flags = _default_flags + ["-Os"]
mode_release_flags = _default_flags + ["-O3"]

android_release_modes = ["release"]
android_sign_config = "./keystore.properties"

## gcc specifics

_gcc_base_flags = [
    "-Werror",
    "-fasynchronous-unwind-tables",
    "-fexceptions",
    "-Wno-unknown-pragmas",
]

gcc_flags = _gcc_base_flags + [
    "-fstack-protector",
    "-fstack-protector-strong",
    "-ftrivial-auto-var-init=zero",
    "-D_GLIBCXX_ASSERTIONS",
    # -fhardened reports our explicit -D_FORTIFY_SOURCE/-D_GLIBCXX_ASSERTIONS
    # as "not enabled by -fhardened"; identical values, so silence it
    "-Wno-hardened",
    # "-fconcepts-diagnostics-depth=2",/
    # hide pragma messages
    # "-ftrack-macro-expansion=0",
    # "-fno-diagnostics-show-caret",
]

# not in gcc_flags: -fhardened under -O0 turns off fortify and warns
# (-Whardened), which -Werror fails in fast mode
mode_debug_gcc_flags = ["-fhardened"]
mode_size_gcc_flags = ["-fhardened"]
mode_release_gcc_flags = ["-fhardened"]

mode_size_gcc_link = ['-s']
mode_release_gcc_link = ['-s']

gcc_link = [
    "-Wl,-z,defs",
    "-Wl,-z,now",
    "-Wl,-z,relro",
]

# Position Independent Executable for security hardening - only for binaries.
gcc_shared_bin_link = [
    "-pie",
]

## clang specifics

clang_flags = [
    "-Werror",
    "-Wno-unused-command-line-argument",
    "-Wno-unknown-pragmas",
    # tolerate gcc-only -Wno-* on older clangs (clang-18 errors with -Werror)
    "-Wno-unknown-warning-option",
    # clang-22+ flags char8_t->char32_t inside vendored gtest headers
    "-Wno-character-conversion",
    "-fstack-protector-strong",
    "-ftrivial-auto-var-init=pattern",
    "-D_GLIBCXX_ASSERTIONS",
]

clang_gnu_flags = [
    "-fstack-clash-protection",
]
# gcc gets it from -fhardened
clang_gnu_x86_64_flags = ["-fcf-protection"]
# clang uses libstdc++ by default on Linux, libc++ on macOS
# use clang-musl-libs if you need different libs for musl
clang_libs = ['stdc++']
clang_defines = [
    'LLVM_ENABLE_EH=YES',
    'LLVM_ENABLE_RTTI=ON',
]

mode_size_clang_link = ['-s']
mode_release_clang_link = ['-s']

clang_link = [
    "-Wl,-z,now",
    "-Wl,-z,relro",
]

clang_shared_bin_link = [
    "-pie",
]

## fil-c specifics

# Fil-C is a clang 20 fork carrying its own musl sysroot and libc++, so neither
# the clang_* keys (different selector token) nor clang_libs = ['stdc++'] apply:
# its clang++ driver links libc++ by itself.
# -Werror is deliberately left off until the modules are warning-clean under it.
filc_flags = [
    "-Wno-unused-command-line-argument",
    "-Wno-unknown-pragmas",
]

## mingw specifics

# llvm-mingw's clang warns on un-annotated pointers in unpatchable C headers
# (libzip, openssl) — gcc-mingw silently ignores the unknown -Wno- form
mingw_flags = _gcc_base_flags + [
    "-fstack-protector",
    "-fstack-protector-strong",
    "-ftrivial-auto-var-init=pattern",
    "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
    "-Wno-nullability-completeness",
]

if hasattr(sys.stdout, 'isatty') and sys.stdout.isatty():
    gcc_flags.append("-fdiagnostics-color=always")
    mingw_flags.append("-fdiagnostics-color=always")

## zig specifics

zig_flags = [
    "-fstack-protector-strong",
    "-ftrivial-auto-var-init=pattern",
    "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
]

zig_link = [
    "-Wl,-z,now",
    "-Wl,-z,relro",
]

zig_shared_bin_link = [
    "-pie",
]

## ndk specifics

ndk_flags = [
    "-fstack-protector-strong",
    "-ftrivial-auto-var-init=pattern",
    "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
]

## emscripten specifics

# re-enable C++ exception catching (emscripten disables it by default for size):
# the sihd libs catch internally (e.g. Json::parse wraps simdjson_error into
# std::runtime_error). Without landing pads at compile time those catch blocks
# are no-ops and exceptions escape uncaught.
# threads must be enabled at compile (-pthread) and link (USE_PTHREADS) for every
# em binary: sihd is threaded across all modules, so std::thread otherwise throws
# "thread constructor failed: Not supported" at runtime. PROXY_TO_PTHREAD moves
# main() onto a worker so the host thread stays free to service pthread spawns
# (without it threaded executables deadlock on join/condvar).
em_flags = ["-sDISABLE_EXCEPTION_CATCHING=0", "-pthread"]
em_link = [
    "--emrun",
    "-sDISABLE_EXCEPTION_CATCHING=0",
    "-sUSE_PTHREADS=1",
    "-sPTHREAD_POOL_SIZE=navigator.hardwareConcurrency",
    "-sPROXY_TO_PTHREAD",
]
mode_size_em_link = ['--strip-debug']
mode_release_em_link = ['--strip-debug']

## windows specifics

# _WIN64 -> activates sihd functionalities
# _WIN32_WINNT -> activates higher version of WIN functionalities (mingw)
# NTDDI_VERSION -> activates higher version of WIN functionalities (mingw)
# 0x0602 (Win8): CopyFile2 and friends
windows_defines = [
    "_WIN64",
    "_WIN32_WINNT=0x0602",
    "NTDDI_VERSION=0x06020000",
    "_ISOC99_SOURCE",
]

## test specifics

test_extlibs = ['gtest']
test_libs = ['gtest']

## bench specifics

bench_extlibs = ['benchmark']
bench_libs = ['benchmark_main', 'benchmark']

# emscripten test binaries run under node: propagate the gtest exit code and
# give the real filesystem so file-based tests work. Exception catching is
# re-enabled globally for em (see em_flags).
test_web_link = [
    "-sEXIT_RUNTIME=1",
    "-sNODERAWFS=1",
    "-sALLOW_MEMORY_GROWTH=1",
]

## demo specifics

demo_extlibs = ['cli11']


def configure(app):
    # depends on app.version, set after the app module is loaded
    major, minor, patch, suffix = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)([-+].*)?", app.version).groups()
    app.defines = [
        "SIHD_VERSION_MAJOR=" + major,
        "SIHD_VERSION_MINOR=" + minor,
        "SIHD_VERSION_PATCH=" + patch,
    ]
    if suffix:
        app.defines.append('SIHD_VERSION_SUFFIX=\\"{}\\"'.format(suffix))
