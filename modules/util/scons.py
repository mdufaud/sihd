from sbt.core import utils

Import('env')

builder = env.builder()
conf = env.module_conf()

version = env.app().version
major, minor, patch = utils.split_version(version)[0].split(".")
env.build_config_header("config.hpp.in", "sihd/util/config.hpp", {
    "@MAJOR@": major,
    "@MINOR@": minor,
    "@PATCH@": patch,
    "@VERSION@": version,
})
# apart from config.hpp: build.hpp is included almost everywhere, a new version must not rebuild it all
env.build_config_header("build_config.hpp.in", "sihd/util/build_config.hpp", {
    "@STATIC@": "#define SIHD_STATIC" if builder.build_static_libs else "",
})

srcs = Glob('src/*.cpp')

lib = env.build_lib(srcs)

sihd_util_libname = env.module_format_name()

env.build_demo("demo/util_demo.cpp", name = "util_demo", libs = [sihd_util_libname])
env.build_bench(Glob('bench/*.cpp'), libs = [sihd_util_libname])

for src in Glob('fuzz/*.cpp'):
    env.build_fuzz(src, name = sihd_util_libname + '_' + env.file_basename(src), libs = [sihd_util_libname])

test_srcs = [f for f in Glob('test/*.cpp') if 'CppModules' not in str(f)]
test_kwargs = {}
if builder.is_cpp_modules and builder.build_tests:
	test_srcs += Glob('test/modules/*.cpp')
	test_srcs += env.build_cpp_modules('test/modules/TestGreeting.cppm')
	test_kwargs['cpp_modules'] = ['sihd.util.test.greeting']

test = env.build_test(test_srcs,
					  libs = [sihd_util_libname],
					  **test_kwargs)

env.export_test(includes = ['test/clock', 'test/wait', 'test/watchdog', 'fuzz'])
