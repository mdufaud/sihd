Import('env')

env.AppendUnique(CPPPATH=[Dir("src").srcnode().abspath])

completer = "src/Completer.cpp"

bin = env.build_bin(["src/main.cpp", completer], name = "sihd_lua")

test = env.build_test(Glob("test/*.cpp") + [completer])

Return("bin")
