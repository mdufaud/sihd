Import('env')

conf = env.module_conf()

## Compile files by modules

src_dir = Dir("src")
test_dir = Dir("test")

modules = env.modules_to_build()

srcs = [src_dir.File("Vm.cpp"), src_dir.File("LuaGil.cpp")]
tests = [test_dir.File("main.cpp")]
bound_modules = []
for module in modules:
    if module == "lua":
        continue
    # Glob, never isdir(): variant subdirectories may not exist on a fresh
    # build tree while Glob still resolves sources through the variant mapping
    module_srcs = Glob(str(src_dir) + "/{}/*.cpp".format(module))
    if not module_srcs:
        continue
    bound_modules.append(module)
    srcs += module_srcs
    tests += Glob(str(test_dir) + "/{}/*.cpp".format(module))

# the consumers (luabin, sihd/lua.hpp) must know which bindings exist
env.build_config_header("config.hpp.in", "sihd/lua/config.hpp", {
    "@BINDINGS@": "\n".join("#define SIHD_LUA_WITH_{} 1".format(m.upper()) for m in sorted(bound_modules)),
})

lib = env.build_lib(srcs)
test = env.build_test(tests, libs = [env.module_format_name()])

Return('lib')
