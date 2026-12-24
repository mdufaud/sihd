# luabin

`sihd_lua` is a line-based Lua REPL on top of the `lua` module. It loads every sihd Lua binding compiled in the build, then runs each line as a Lua chunk. In a terminal the line is edited with completion and history (`CliComponent` of the `tui` module), otherwise standard input is read one line at a time.

| | |
|---|---|
| Depends on | `lua`, `tui` |
| External libraries | lua 5.3, ftxui |
| Platforms | all but android (web only reads redirected input) |
| Build | `make lua=1 m=util,sys,core,tui,lua,luabin` |
| Header | none (executable, source in `modules/luabin/src/main.cpp`) |

## Capabilities

- Loads the util, sys, json, core, csv, zip, zlib, net and http bindings that are compiled in, in that order (a derived class needs its base registered first), through `SIHD_LUA_WITH_<MODULE>` from the generated `lua` config header.
- Sets `package.path` to `<executable dir>/etc/sihd/lua/?.lua` and runs `require 'luabin.preload'`, which defines `table_print(tbl)` (prints each key and value). The `etc` directory is copied next to `bin` by the build.
- Prints the prompt `$> ` and runs each input line with `Vm::do_string`. A Lua error is written to stderr with its code and does not stop the loop. Input ends at EOF, or Ctrl+D on an empty line.
- Editing: Left, Right, Home and End move the cursor, Up and Down browse the lines of the session that start with the typed text, Ctrl+C drops the line. While a script runs the terminal is its own: it can read standard input, and Ctrl+C stops the interpreter.
- Tab completes the word on the left of the cursor, a second Tab or Shift+Tab picks in the menu, Escape cancels:
  - `co`: globals and Lua keywords.
  - `sihd.core.Dev`: content of namespaces and tables, `__index` tables included.
  - `node:`: methods. `node.`: methods, properties and children.
  - `node:find("a.b`, `find_channel`, `get_child`, `get_channel`, `remove_child_name`: names of the tree.
- Completion never runs Lua code: nothing is proposed after a call (`f().`) or when an `__index` function would have to be called. The keys of `set_conf` are not known.
- Each line is a separate chunk: a statement that spans several lines must be written on one line.

Build and run (from the repository root, after the build above):

```sh
LD_LIBRARY_PATH=build/last/lib build/last/bin/sihd_lua
echo 'print(sihd.version)' | LD_LIBRARY_PATH=build/last/lib build/last/bin/sihd_lua
```

`build/last` is the symlink to the most recent build directory.

## Example

Not applicable: `luabin` is an executable without a public API.

## Scripting

Not applicable: `luabin` is a host program. Scripts reach the same bindings as with `lua`, documented in `docs/modules/lua.md`.
