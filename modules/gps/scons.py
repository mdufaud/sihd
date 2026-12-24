Import('env')

builder = env.builder()

sources = Glob('src/*.cpp')
test_sources = Glob('test/*.cpp')
if builder.build_platform == "windows":
    sources += Glob('src/windows/*.cpp')
else:
    sources += Glob('src/linux/*.cpp')

lib = env.build_lib(sources)

if builder.build_platform == "android":
    env.build_demo(["demo/android/nmea_android.cpp"], name = "nmea_android", libs = [env.module_format_name()], android_dir = "android")
else:
    for src in Glob('demo/*.cpp'):
        env.build_demo(src, name = env.file_basename(src), libs = [env.module_format_name()])

test = env.build_test(test_sources, libs = [env.module_format_name()])

for src in Glob('fuzz/*.cpp'):
    env.build_fuzz(src, name = env.module_format_name() + '_' + env.file_basename(src), libs = [env.module_format_name()])

Return('lib')
