Import('env')

builder = env.builder()
sihd_usb_libname = env.module_format_name()

sources = Glob('src/*.cpp')
test_sources = Glob('test/*.cpp')
if builder.build_platform != "windows":
    sources += Glob('src/linux/*.cpp')
    test_sources += Glob('test/linux/*.cpp')

lib = env.build_lib(sources)

if builder.build_platform == "android":
    env.build_demo("demo/android/usb_control.cpp", name = "usb_control", libs = [sihd_usb_libname], android_dir = "android")
else:
    for src in Glob('demo/*.cpp'):
        env.build_demo(src, name = env.file_basename(src), libs = [sihd_usb_libname])

# test/linux/FakeUsbDevice.cpp serves a fake usb device under umockdev-wrapper when umockdev is installed
test_env = env.Clone()
test_env.Append(**env.app().find_umockdev(env))
test = test_env.build_test(test_sources, libs = [sihd_usb_libname])

Return('lib')
