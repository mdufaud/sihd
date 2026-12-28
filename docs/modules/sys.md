# sys

The `sys` module wraps operating-system facilities behind typed C++ APIs: files and filesystem queries, child processes, signals, inter-process primitives, desktop input and capture, users and privileges, and system information. Most APIs are portable across Linux and Windows; Linux-only and Windows-only features live in `sihd::sys::linux_` and `sihd::sys::windows_`. Most functions report errors through `sihd::util::Result`, and platform-dependent APIs expose a `supported` constant that tells whether they are built for the current platform.

| | |
|---|---|
| Depends on | `core` |
| External libraries | Linux: libuuid, libcap, libdbus-1. Windows: system libraries (advapi32, ole32, psapi, ws2_32, runtimeobject, and others). Optional desktop backends: X11, Xtst, Xrandr, wayland-client |
| Platforms | Linux, Windows. Android and Emscripten are partial: check the `supported` constant of platform-dependent APIs |
| Build | `make m=sys` |
| Header | `#include <sihd/sys/Process.hpp>` (one header per class or namespace) |

## Capabilities

### Files and filesystem

- `File`: buffered wrapper over a `FILE *` or a file descriptor, with `open`, `read`, `write`, `read_line`, `seek`, `tell`, `flush`, `set_buffer_size` and `lock`/`trylock`. `open(path, mode)` takes a fopen mode; `open(path, OpenOptions)` (`read`, `write`, `create`, `truncate`, `exclusive`, `append`, `permissions` of a created file) also creates without truncating or refuses an existing file (`already_exists`); truncate or append without write, exclusive without create, or neither read nor write is `invalid_argument`. A refused open (`open`, `open_fd`, `open_tmp`, `open_tmpfile`) keeps the file already open. A closed `File` refuses reads, writes, seeks, `tell` and `flush` with `not_initialized`; `eof` is true and the locks do nothing. `trylock` is always false on Windows. A started program does not inherit the file (Linux).
- `LineReader`: buffered line reader over a `File` or a path: `open`, `read_next`, `get_read_data`. `LineReaderOptions::max_line_buffsize` bounds a line (0, the default, is unbounded): a longer one is `overflow`, the next read returns the line after it. `fast_read_line` reads one line from a `FILE *` (default `stdin`).
- `FileMutex`: inter-process lock on a file: `lock`, `try_lock`, `try_lock_for`, `lock_shared`, `unlock`.
- `MappedFile`: memory-mapped file: `create`, `open_read_only`, `open_read_write`, `data`, `size`, `sync`, `clear`.
- `TmpDir`: temporary directory removed on destruction; `path()`.
- `PathManager`: ordered search path list, safe to share between threads: `push_front`, `push_back`, `find`, `find_all`, `remove`. An absolute search or one leaving the directory by `..` finds nothing, links are followed.
- `fs` (namespace): path helpers (`combine`, `parent`, `filename`, `extension`, `normalize`, `realpath`, `jail` (a relative root is taken from the working directory)); queries (`exists`, `is_file`, `is_dir`, `is_symlink`, `file_size`, `times`, `free_space`, `total_space`, `mounts`, `mount_type`, `storage_medium`); permissions (`permission_get`, `permission_set`, `permission_add`, `permission_rm`, `permission_to_str`); operations (`make_directories`, `remove_directories` (empties a directory, refuses a link; on Windows a junction or other reparse point is removed or refused like a link, its target is kept), `copy_file` with progress callback (copied beside the destination then renamed over it: a failed or cancelled copy keeps the old destination, a link destination is followed, a hard link to the old destination keeps the old content; the setuid and setgid bits are not copied), `rename`, `truncate`, `make_file_link`, `make_dir_link`, `make_hard_link`, `read_link`, `chdir`); content (`read_all`, `read`, `read_line`, `read_lines`, `write` and `write_binary` with append, `write_private` for a secret: an owner-only file renamed over the target); listing (`children`, `recursive_children`: a directory ends with a separator, on a file system without entry types too; links are not followed).

### File watching

- `FileWatcher`: observable runnable reporting `FileWatcherEvent` values for watched paths: `watch`, `unwatch`, `is_watching`, `run` (reports every change queued since the previous run, up to 64 change batches per watched path on Windows), `events`. The `opened`, `accessed` and `closed` event types are Unix-only. A file moved out of a watched directory is `deleted`, one moved in is `created`, `renamed` is a move inside one directory. Two paths of one directory or file share its watch: each gets the events, unwatching one keeps the other. `clear` only forgets the paths. A watch whose read fails (directory deleted, share lost) reports `terminated` and is removed.
- `FilePoller`: polling alternative that reports files created, removed or changed under a tree: `watch`, `unwatch`, `run`, `created`, `removed`, `changed`.
- `FileCache`: in-memory cache of file contents, kept coherent through a `FileWatcher`, including a file replaced by a rename: `add`, `get` (empty for an unknown or unreadable file), `remove`, `clear`. A file unreadable at `add` stays watched: `get` reads it once it can.

### Processes

- `Process`: spawns a child from an argument list or a function and manages it: `execute`, `wait_exit`, `wait_any`, `has_exited`, `return_code`, `kill`, `terminate`. A child never inherits the pipes of another `Process`, and a failed `execute` closes the child side of its pipes. A function child closes the pipe ends of every `Process` and keeps the other descriptors of the caller. A descriptor given to `stdin_from`, `stdout_to` or `stderr_to` stays open in the caller. `execute` reports a program that cannot be executed, with fork as with spawn. On Windows a child inherits its three standard streams only, through an explicit handle list; a program named without a path is searched beside the executable, in the system directories and in the absolute entries of `PATH`, never in the current directory; a `.bat` or `.cmd` target is refused (`invalid_argument`) since `cmd.exe` would parse its arguments again: run `cmd /c` yourself with trusted arguments.
  - Redirections: `stdin_from`, `stdout_to` and `stderr_to` (string, callback, fd or another `Process`), `*_close`, `stdout_to_file`, `stderr_to_file`. `can_read_pipes` stays true while a captured output pipe has not reached its end of file or input is queued. `terminate` drains up to a full pipe of pending output before closing.
  - Stdin: `stdin_from(string)` queues input before or after `execute`: it is written as the child reads it, pumped by `read_pipes` or the service loop, never blocking the caller; `stdin_close` on a running child sends the end of file once the queued input is written; input queued after the child stdin is closed is dropped. `stdin_from(fd)` and `stdin_from_file` replace the whole stdin, so they throw `std::logic_error` on a running process (a `Process` given to `stdout_to` or `stderr_to` included): set them before `execute`.
  - Environment: `env_set`, `env_get`, `env_rm`, `env_load`, `env_clear`.
  - Execution settings: `set_chdir`, `set_nice`, `set_scheduler`, `set_affinity`.
  - POSIX-only: `set_chroot`, `set_force_fork`, `wait_stop`, `wait_continue` and the signal-exit queries. `set_chroot` always forks and starts the child at the new root.
- `proc::execute`: runs a command asynchronously and returns `std::future<int>`. Configured by `proc::Options` (timeout, stdin, stdout and stderr callbacks, environment, nice, scheduler, affinity). Not available on Emscripten (`proc::supported`).
- `Environment`: environment variable set used by `Process`: `from_current`, `load`, `set`, `get`, `rm`, `clear`, `expand`.
- `program`: `path()` of the running executable and `find_symbol` in the loaded binaries.
- `ProcessInfo`: inspects one process by pid or name: `pids`, `get_all_process_from_name` (regex), `name`, `cmd_line`, `exe_path`, `cwd`, `env`, `creation_time`, `metrics`, `write_into_stdin` (refused when that stdin is a regular file, always refused on Windows).
- `ProcessMonitor`: observable periodic sampler of matching processes: `set_frequency`, `set_name_filter`, `start`, `stop`, `samples`, `sample(pid)`.
- `sched` (namespace): per-process nice value, scheduling policy and priority, and CPU affinity: `nice`, `set_nice`, `scheduler`, `set_scheduler`, `scheduler_priority`, `affinity`, `set_affinity`.

### Applications and daemons

- `App`: CLI application built on `util::CliApp`. Maps signals to actions (`SigAction`: `stop`, `ignore`, `reload`, `callback`), exposes `daemon()` and `on_signal`. A `daemon.user` or `daemon.group` conf that does not resolve fails the app: both are resolved before either is set, so a refused one leaves the daemon as it was.
- `Daemon`: runs the process as a daemon with user, group, pid file and working directory: `set_user`, `set_group`, `set_pid_file_path`, `set_working_dir_path`, `set_umask` (0077 by default: the daemon creates owner-only files; the `umask` conf is octal text, `"0027"`), `run`. Not available on Windows. The pid file is never opened through a symbolic link and is only removed by the daemon holding its lock. `set_group` without `set_user` drops to that group only, which needs the right to change groups, unless the process is not root and already runs with that group. A crash signal ends the daemon with the signal number as exit status.
- `CrashHandler`: installs a handler for fatal signals that writes a backtrace to `Options::dump_path`: `install`, `uninstall`, `is_installed`. On Linux the dump file has mode 0600 and a symbolic link in its place is not followed.

### Signals

- `signal` (namespace): process-wide signal handling: `handle`, `unhandle`, `ignore`, `set_exit_config`, `status`, `last_received`, `stop_received`, `termination_received`, `dump_received`, `should_stop`, `reset_received`, `kill`, `name`. `block_thread` and `unblock_thread` return `not_supported` on Windows.
- `SigHandler`: RAII handler for one signal: `handle`, `unhandle`, `call_previous_handler`, `is_handling`.
- `SigWatcher`: observable watcher that runs a worker thread and calls a callback when watched signals arrive: `add_signal` and `rm_signal` (before `start` only), `set_polling_frequency`, `start`, `stop`, `is_running`. Uses `signalfd` on Linux (`stop` wakes it; a signal taken by a thread that does not block it is seen at the next polling interval) and `sigwait` on other POSIX systems. `stop` from the callback throws `std::logic_error`.
- `SigWaiter`: waits for one configured signal up to a timeout (`Conf`): `received_signal`.
- `SigThreadBlocker`: RAII guard that blocks signals on the calling thread (POSIX-only).
- `BrokenPipeGuard`: RAII guard under which a write to a closed pipe or socket fails instead of killing the process with `SIGPIPE`, for libraries whose writes cannot take `MSG_NOSIGNAL` (OpenSSL). Same api everywhere, does nothing on Windows and web.

### Inter-process communication and I/O

- `SharedMemory`: named shared memory segment: `create` (an existing name is `already_exists`), `attach`, `attach_read_only` (more than the segment holds is `invalid_argument`; Windows compares with the size rounded up to a page), `data`, `size`, `clear`.
- `Semaphore`: named cross-process semaphore: `create`, `attach`, `wait`, `try_wait`, `wait_for`, `post`, `value`. Not available on Android or Apple.
- `MessageQueue`: named queue of byte messages with priorities: `create`, `open`, `send`, `try_send`, `timed_send`, `receive`, `try_receive`, `timed_receive`, `set_nonblocking`. Not available on Android or Apple. On Windows the queue is a named pipe: only the effective user of the creator opens it (`mode` is ignored), remote clients are refused and the client only lets the server identify it. A message over `max_message_size` is `overflow`; a process that called `open` does not know that size, its sends are bounded by the queue capacity and the creator drops an oversized one with `overflow`.
- `MemLock`: RAII page lock for a memory range (wraps `os::mem_lock`).
- `Poll`: observable blocking service that waits for file descriptor readiness: `set_read_fd`, `set_write_fd`, `rm_read_fd`, `rm_write_fd`, `set_timeout`, `poll`, `events`.
- `EventPoll`: the `Poll` api where the fds can change during the wait and `stop()` / `request_stop()` end the wait at once. `epoll` with an eventfd wake up on Linux (a pipe on emscripten 6+, from a pthread), `WSAPoll` with a loopback wake up socket on Windows (a spawned process does not inherit it). The constructor throws when the platform poller cannot be created; only the service loop (`start()`) logs. `set_read_fd` returns false for a fd the platform cannot watch (a regular file with epoll), or a new fd past `set_limit` (no limit by default). Used by `TcpServer` (clients added from sender threads) and the Linux `SigWatcher`.
- `Pty`: pseudo-terminal abstraction; `create` returns the platform implementation: `set_shell`, `set_args`, `set_env`, `set_size`, `spawn`, `read`, `write`, `resize`, `send_eof` (the terminal EOF character, the child keeps its output; a program that switches the terminal to raw mode after it, as readline does at start, never sees it: send it once the program shows its prompt), `wait`, `terminate`. Check `Pty::is_supported()` first. On Windows `read_fd` is -1 (no pollable descriptor) and `spawn` searches the shell as `Process` does.
- `SerialPort`: serial port (UART, USB adapter, `COM` port): `open(path, Settings)` with the baud rate, data bits, parity, stop bits and flow control (115200 8N1 by default), `read`, `write`, `drain`, `discard`, `pollable_fd` (`not_supported` on Windows). Refuses a port another program holds with `would_block`. See [Serial port and GPIO](#serial-port-and-gpio).
- `DevSerial`: `core` device around a `SerialPort`: channels `rx`, `tx` and `connected`. See [Serial port and GPIO](#serial-port-and-gpio).
- `StreamCapture`: captures everything written to a `FILE *` (for example stdout) and returns it with `str()`.

### Dynamic loading

- `DynLib`: shared library handle: `open`, `open_system`, `load_symbol`, `load_function<F>`, `close`, `is_open`. `DynLib(file)` opens at construction and throws `std::runtime_error` on failure. `open` hands its file name or path to the loader untouched, no prefix or extension guessed. `open_system` refuses a path and loads a system library by name only: Windows searches System32 alone (`LOAD_LIBRARY_SEARCH_SYSTEM32`), so a planted DLL in the application directory, the current directory or the `PATH` is never picked; Linux goes through the dynamic loader search path, which never includes the current directory. `load_function<F>` returns the symbol as an `F *` function pointer. `DynLib::supported` is false where the libc has no usable loader: Emscripten and statically linked Linux builds (musl's static `dlopen` always fails, static glibc loads a second libc). Static Windows builds keep it: `LoadLibrary` lives in kernel32, always dynamic.
- `PluginLoader`: creates `Named` objects from a library (`create_from_library`) or from a class linked in the binary (`create_from_linked`), and unloads libraries (`unload`). `create_from_library` takes the library name and loads `lib<name>.so` on Linux, `<name>.dll` on Windows.
- `device_tree::load(parent, json)` (`device_tree.hpp`): builds a `core` device tree under `parent` from a JSON object with optional `channels`, `links` and `devices`. A channel is `{"name", "type", "size" (default 1), "capacity" (makes it resizable)}`, `links` maps a link name to a path (`Node::add_link`), a device is `{"class", "name", "conf", "channels", "links", "devices"}` created by `PluginLoader::create_from_linked` (the class registered with `SIHD_REGISTER_FACTORY` and linked in the binary; a static build without the factory table, Emscripten, resolves no class) and configured with `Configurable::set_conf`. Unknown keys, wrong value types, an unknown class, a class that is not a `Device` and a name already taken are errors (`Result<void>`, nothing logged); the devices added before an error stay in `parent`. Links are only declared: they resolve at `start()` like any other link, in any order.

### Desktop integration

Linux backends (X11, Wayland) compile only when the `x11=1` or `wayland=1` build option is set. Windows backends are always built. Check each namespace's `supported()` function: it is a runtime call because the backends are a build option, so no define leaks into the public headers.

- `clipboard`: `get_raw` (all or selected MIME types), `to_text`, `to_image`, `set` (text, `Bitmap` or raw MIME data), `set_raw`. One read takes 64 MiB at most on Linux, all MIME types together: what goes over is left out.
- `screenshot`: `take_screen`, `take_under_cursor`, `take_focused`, `take_window_name`, each filling a `Bitmap` top row first.
- `screen`: `monitors`, `primary`, `containing(x, y)`, returning `screen::Monitor` geometry, scale and DPI.
- `keyboard`: `type_text` (UTF-8, punctuation and spaces included), `key_press` with `Modifiers`, `key_down`, `key_up`.
- `mouse`: `mouse_move`, `mouse_move_by`, `mouse_button`, `mouse_click`, `mouse_scroll`.
- `Bitmap`: in-memory pixel buffer: `create`, `fill`, `get`, `set`, `save_bmp`, `read_bmp`, `to_bmp_data`, `read_bmp_data`.
- `DesktopNotifier`: desktop notifications: `notify` a `Notification` (summary, body, icon, `Urgency`, optional timeout) and get its id, `close(id)`. A timeout that is not positive is rejected (`invalid_argument`). Linux sends them to the `org.freedesktop.Notifications` service of the session bus (D-Bus): the icon is an icon name or a path, the urgency maps to the `urgency` hint, the timeout to the expiration (server default when unset, a sub-millisecond timeout rounds up to 1 ms); the server capabilities are asked once per connection so that the body is escaped when the server reads markup; `set_app_name` and `set_app_id` (the `desktop-entry` hint) are optional; ids come from the server, so any notifier can `close` them. Windows shows WinRT toasts and requires `set_app_id` (AppUserModelID): the first `notify` registers it under `HKCU\Software\Classes\AppUserModelId\<id>` (per user, no admin rights, how unpackaged apps get a notification identity) with `set_app_name` as display name; the icon is an image path, `low` shows a silent toast, `critical` a long one (`duration="long"`), `normal` a short one with sound; the timeout is ignored (the system sets the display time); ids are per notifier and `close` only reaches the toasts of its own notifier. Other platforms return `not_supported`.
- `PowerInhibitor`: keeps the machine awake while it lives: `inhibit_sleep(reason)`, `inhibit_display(reason)`, `release`, `is_sleep_inhibited`, `is_display_inhibited`, see [Desktop services](#desktop-services).
- `SleepWatcher`: `start(callback)` gets `Event::suspending` before the system sleeps and `Event::resumed` after, `stop`, `is_running`.
- `SecretStore`: one secret per service and account in the keyring of the user: `store`, `lookup`, `remove`, `set_prompt_timeout`.
- `desktop`: `open_uri` in the default application of its scheme, `open_file`, `reveal` a file in the file manager, `color_scheme` (`no_preference`, `dark`, `light`).
- `network`: `connectivity` as the system network manager sees it (`unknown`, `none`, `portal`, `limited`, `full`).

### Users, privileges and sessions

- `user` (namespace): `UserId` and `GroupId` (`BasicId`), `effective_user`, `real_user`, `effective_group`, `groups`, `name`, `name_of`, `user_id_of`, `group_id_of`, `primary_group_of`, `is_root`. `drop_privileges` is POSIX-only. On Linux the id 4294967295 is invalid.
- `Impersonation`: runs code as another user: `impersonate_with_credentials` (Windows), `impersonate_as` (Linux, privileged), `revert`, `impersonating`. On Linux the supplementary groups of the thread become the target group alone, and `revert` restores them. Without the right to change them, only a user the process already holds can be impersonated, with the groups unchanged.
- `cap` (namespace) and `CapabilitySet`: capability names and state (`all`, `from_name`, `to_name`, `available`, `has`, `set_ambient`, `drop_bounding`), and per-process raise, drop and apply through `CapabilitySet`. Linux exposes the full capability list (`cap::count` is 41); other platforms expose the common subset.
- `session::sessions`: logged-in sessions with user, device, host and state. The device is empty for a session without a terminal, the host for a local one.
- `power`: `batteries` and `ac_lines` with charge, state and time estimates.

### System information

- `info` (namespace): `total_ram`, `available_ram`, `total_swap`, `free_swap`, `cpu_count`, `physical_core_count`, `cpu_times`, `CpuUsage` (`sample`, then `usage` and `per_core_usage`), `cpu_frequency`, `os_info`, `hostname`, `domain`, `uptime`, `load_average`, `hardware_identity`.
- `os` (namespace): file descriptor helpers (`fd_type`, `is_tty`, `is_pipe`, `set_nonblocking`, `bytes_available`, `dup`, `dup2`, `ioctl`, `setsockopt`), error strings (`last_error_str`, `last_socket_error_str`), memory (`current_rss`, `peak_rss`, `mem_lock`, `mem_unlock`), `backtrace` (real output on glibc and Windows only), `exists_in_path`, and detection of valgrind, qemu, debugger and Wine.
- `env` (namespace): `get`, `set`, `unset`, `list`, `expand` on the current process environment.
- `console` (namespace): `size`, `is_interactive`, `enable_vt`, `set_output_utf8`; RAII guards `RawMode` and `NoEcho` on a file descriptor.
- `services`: `service_port` and `service_name` lookups from the system service database.
- `Uuid`: UUID parsing and name-based UUIDs under a namespace (`Uuid(namespace, name)`); namespace constants `DNS()`, `URL()`, `OID()`, `X500()`.

### Logging

- `LoggerFile`: `ALogger` sink that writes to a file: `set_path`, `set_append`, `set_pattern`, `is_open`.
- `LoggerSystem`: `ALogger` sink for the system log: syslog on Linux, the Windows Event Log on Windows. `set_facility` applies to syslog.

### Linux only (`sihd/sys/linux/`, namespace `sihd::sys::linux_`)

Every header in `sihd/sys/linux/` raises a compile error on other platforms.

- `linux_::dbus::Connection`: D-Bus connection to the `session` or `system` bus, or to a bus address: `open` (replaces an open connection on success only), `is_open`, `add_match`, `remove_match`, `request_name` (`NameOptions`: `allow_replacement`, `replace_existing`, `queue`), `release_name`, `name_has_owner`, `credentials` of a caller (user, pid, groups), `interrupt`, and `disable_auto_start` so its calls fail instead of starting an unowned activatable service. A `Message` starts empty and its members fill it: `method_call`, `signal`, `properties_get` and `properties_get_all` replace what it holds on success and keep it on failure, then `set_no_reply`, `add` (one `Value`, or several in one call) and `add_unix_fd` write it and `type`, `path`, `interface`, `member`, `sender`, `destination`, `signature`, `serial`, `reply_serial`, `expects_reply`, `error_name`, `to_error`, `changed_property` of a `PropertiesChanged` signal (the value of that property, `nullopt` when the signal does not carry it) read it. `method_return` and `error_return` return the reply to a received call. An empty message reads as empty, and every action on it fails with `not_initialized`. `call` waits for one reply, `call_all` sends every request before awaiting the replies, in request order; `send`, `receive` (fills the message, `false` once the timeout elapsed or `interrupt` ran) and `receive_until` (fills it with the first accepted message, `timeout` otherwise) stay asynchronous. An error reply becomes `permission_denied` for `AccessDenied`, `timeout` for `NoReply`, `invalid_argument` for `InvalidArgs`, `not_supported` for `NotSupported`, `io_error` otherwise, its message starting with the error name (`has_error_name`). `Value` builds an argument from C++ types, its signature inferred: the fixed types, `const char *`, `std::string` and `ZStringView` as `s`, `ObjectPath` as `o`, `Signature` as `g`, `Struct`, `Variant`, `std::vector<T>` as `aT`, `std::map<K, V>` as `a{KV}`, `Dict` (a vector of key and value pairs) as `a{sv}` and `Value::variant_dict(map)` as `a{Kv}`. A brace list follows `sihd::json`: pairs `{"key", value}` make an `a{sv}`, `{}` an empty one, any other list an array typed by its first item, an item of another type failing when written. An int literal is `i` (`uint32_t {5}` for a `u`), `Value {x}` is an array holding `x`, and inside a list of values a dict is spelled `Dict {...}`. The whole tree is built before it is written, one `Value` per byte of an `ay`. `Appender` writes a `Value` (`add`, several in one call, `add_unix_fd`) or streams containers (`open_array`, `open_variant`, `open_struct` and `open_dict_entry` returning the child to fill, `close`), checked against their signature and their nesting order (a struct closes with at least one field), so libdbus never aborts; a container dropped unclosed, or a `Value` whose content fails midway, abandons the whole message; `Iter` reads them back (`get`, `get_array`, `get_byte_map`, `get_unix_fd` as an owning `UnixFd`, `signature`, `recurse` into a child `Iter`, a range-for over the elements from the current one, which moves the `Iter`, `entries<Key>()` for a dict walked by range-for as `[key, value]` with the variants unwrapped, `read<T...>()` for a run of basic values as a tuple, the `Iter` staying where it was). Fixed values cover `bool`, `uint8_t`, `int16_t`, `uint16_t`, `int32_t`, `uint32_t`, `int64_t`, `uint64_t` and `double`. `get_property` / `get_array_property` read one property, `set_property` writes one, `signal_rule` / `properties_changed_rule` build match rules. A thread calling while another one receives needs its own `Connection`: `receive` can steal the reply `call` awaits. Not available on Android or Emscripten. Once a rule of `add_match` names a `sender`, `receive` drops the signals that come from neither that sender, followed through its owner changes, nor the bus, even those sent straight to the connection. A rule without `sender` accepts every signal again. A negative timeout of `call` waits forever. `add` on a sent or received message, and sending a message with an abandoned container, are `invalid_argument`. A signal is received only when its sender is the one named by the rule that matches its path, interface and member.
- `linux_::dbus::ObjectServer`: answers the method calls of registered objects from your `receive` loop, see [D-Bus service](#d-bus-service).
- `linux_::prctl`: process control flags: `set_pdeathsig`, `set_dumpable`, `set_no_new_privs`, `set_child_subreaper`, with matching getters.
- `linux_::cgroup`: cgroup v2 state and limits: `is_container`, `current_group`, `memory_max`, `memory_current`, `cpu_max`, `write_memory_max`, `write_cpu_max`.
- `linux_::ns`: Linux namespaces: `unshare`, `setns`, `id`, `to_str`.
- `linux_::limit`: resource limits: `get` and `set` for a `Resource` (rlimit).
- `linux_::EventFd`: eventfd counter: `open`, `notify`, `read`, `fd`.
- `linux_::TimerFd`: timerfd: `open`, `set(initial, period)`, `disarm`, `wait`, `fd`.
- `linux_::GpioLine`: one line of a gpio chip (`/dev/gpiochipN`, Linux 5.11 or later): `open_input` (bias, debounce, edges), `open_output` (push-pull, open drain, open source), `read`, `write`, `wait_edge`, `fd`, see [Serial port and GPIO](#serial-port-and-gpio).

### Windows only (`sihd/sys/windows/`, namespace `sihd::sys::windows_`)

Every header in `sihd/sys/windows/` raises a compile error on other platforms.

- `windows_::registry`: `Key` opens or creates a key under a `Hive` and reads and writes typed values (`string`, `strings`, `u32`, `u64`, `binary` and the matching `set_*`), with `subkeys`, `value_names`, `remove_value`. `registry::remove` deletes a key. An empty path is `invalid_argument`: it would delete the whole hive.
- `windows_::scm`: service control: `Service` with `open`, `create` (a path with a space must be quoted, else `invalid_argument`), `start`, `stop`, `status`, `set_start_type`, `remove`.
- `windows_::Job`: job object: `create`, `set_limits` (process and job memory, per-process CPU time, kill on close), `assign`, `terminate`, `accounting`, `wait_event`. `assign` takes a running process: children it started before are outside the job.
- `windows_::ComInit`: RAII COM initialization, apartment or multithreaded.
- `windows_::uac::relaunch_elevated`: restarts the executable elevated with the given arguments.
- `windows_::volume`: `query` (root, label, file system, media type, serial) and `eject`.

## Example

```cpp
#include <string>
#include <vector>

#include <sihd/sys/proc.hpp>

using namespace sihd::sys;

int main()
{
    std::string output;
    std::vector<std::string> cmd = {"echo", "test_output"};

    auto future = proc::execute(cmd,
                                proc::Options {.stdout_callback = [&output](std::string_view sv) { output += sv; }});

    int ret = future.get();
    // ret == 0 on success; output holds the captured stdout
    return ret;
}
```

Adapted from `modules/sys/test/TestProc.cpp`.

## Desktop services

`PowerInhibitor`, `SleepWatcher`, `SecretStore`, `desktop` and `network` keep one interface over the standard services of each system. Android and Emscripten return `not_supported`, after the validation of the arguments.

| API | Linux | Windows |
|---|---|---|
| `inhibit_sleep` | login1 `Inhibit` on the system bus, `block` mode | `PowerCreateRequest` + `PowerRequestSystemRequired` |
| `inhibit_display` | portal `Inhibit`, idle flag | `PowerRequestDisplayRequired` + `PowerRequestSystemRequired` |
| `SleepWatcher` | login1 `PrepareForSleep` + a `delay` lock released when the callback returns | `PowerRegisterSuspendResumeNotification` |
| `SecretStore` | Secret Service (`org.freedesktop.secrets`), default collection, attributes `service` and `username` as written by python-keyring and read by `secret-tool` | Credential Manager, generic credential named `service/account`, persisted on the machine |
| `open_uri` | portal `OpenURI` | `ShellExecuteExW` |
| `open_file` | portal `OpenFile` | `ShellExecuteExW` |
| `reveal` | portal `OpenDirectory` | `SHOpenFolderAndSelectItems` |
| `color_scheme` | portal `Settings`, `org.freedesktop.appearance` | registry `AppsUseLightTheme`, unset means `light` |
| `connectivity` | NetworkManager `Connectivity` | `INetworkListManager::GetConnectivity` |

Differences between the systems:

- `set_app_name` names the lock in `systemd-inhibit --list`. Windows has no such field and ignores it.
- `inhibit_sleep` on Linux also blocks a sleep the user asks for. On Windows the user's sleep (power button, lid, Start menu) wins and ends the request.
- `SleepWatcher` holds the sleep until the callback returns, at most `InhibitDelayMaxUSec` (logind, 5 seconds by default). Windows gives about 2 seconds and offers no way to extend them. The callback runs on an internal thread and must not call `stop`.
- `set_prompt_timeout` is how long the keyring may ask the user to unlock it. Until it is set, a needed prompt is refused. Windows never prompts and ignores it.
- `open_uri`, `open_file` and `reveal` wait for the portal's response on Linux, 30 seconds at most, since an application choice can be on screen.
- `connectivity` never reports `portal` on Windows.

The same failure gives the same code everywhere:

| Failure | Code |
|---|---|
| `open_uri` of something without a scheme, of a one-letter scheme or of a `file://` uri | `invalid_argument` |
| `open_file` or `reveal` of a missing path | `not_found` |
| `inhibit_*` when this instance already holds it, `start` of a running watcher | `already_exists` |
| `SleepWatcher::start` without a callback | `invalid_argument` |
| Secret with an empty service or account, a `/` in the service, or over `SecretStore::max_secret_size` (2560 bytes, the Credential Manager limit) | `invalid_argument` |
| `lookup` or `remove` of a secret that does not exist | `not_found` |
| Keyring prompt refused or dismissed, portal request cancelled by the user | `permission_denied` |

On Linux, `SecretStore::store` also returns `not_found` when the keyring has no default collection, `connectivity` returns `not_supported` without NetworkManager, and a keyring prompt without answer returns `timeout`.

```cpp
#include <sihd/sys/PowerInhibitor.hpp>
#include <sihd/sys/SecretStore.hpp>
#include <sihd/sys/SleepWatcher.hpp>
#include <sihd/sys/desktop.hpp>
#include <sihd/sys/network.hpp>
#include <sihd/util/time.hpp>

using namespace sihd::sys;
using namespace sihd::util;

int main()
{
    PowerInhibitor inhibitor;
    inhibitor.set_app_name("recorder");
    auto inhibited = inhibitor.inhibit_sleep("Recording");
    if (!inhibited)
        return 1;

    SleepWatcher watcher;
    auto started = watcher.start([](SleepWatcher::Event event) {
        if (event == SleepWatcher::Event::suspending)
        {
            // flush what must survive the sleep
        }
    });
    if (!started)
        return 1;

    SecretStore secrets;
    secrets.set_prompt_timeout(Duration(time::sec(60)));
    auto stored = secrets.store("recorder", "upload-token", "hunter2");
    auto token = secrets.lookup("recorder", "upload-token");
    if (!stored || !token)
        return 1;

    auto scheme = desktop::color_scheme();
    auto connectivity = network::connectivity();
    if (connectivity && *connectivity == network::Connectivity::full)
    {
        auto opened = desktop::open_uri("https://example.org/");
        if (!opened)
            return 1;
    }
    return scheme ? 0 : 1;
}
```

Adapted from `modules/sys/test/linux/TestPowerInhibitor.cpp`, `TestSleepWatcher.cpp`, `TestSecretService.cpp`, `TestDesktopPortal.cpp` and `TestNetwork.cpp`.

## Serial port and GPIO

`SerialPort` opens `/dev/ttyUSB0`, `/dev/ttyACM0` or `COM3` with its `Settings` and moves raw bytes: nothing is translated, echoed or interpreted. `linux_::GpioLine` holds one line of a gpio chip through the kernel character device, without libgpiod. Both return a `Result` and never log.

- A negative timeout waits forever, zero does not wait. `read` returns as soon as some bytes arrived, not once the buffer is full. A `write` that times out after a part of its bytes returns their number.
- `SerialPort` accepts any baud rate the adapter can produce. The port is read back after its configuration: a rate more than 2 percent away, or a parity, data bits, stop bits or flow control the driver ignored, is `not_supported` (Windows drivers refuse them on their own).
- `pollable_fd` (serial) and `fd` (gpio line with edges) go in a `Poll` or an `EventPoll`.
- A line is `active` or not: with `active_low`, 0 volt reads active and an active output drives 0 volt.
- `wait_edge` returns the oldest edge first, with the time of the interrupt in the clock of `Timestamp`. A jump of `sequence` means the kernel queue overflowed.
- Closing an output releases the line: the chip decides whether it keeps its level.
- The serial port needs the group of its node (`dialout` or `uucp`), the gpio chip often root or a udev rule.

| Failure | Code |
|---|---|
| Baud rate of 0, data bits out of 5 to 8, 5 data bits with 2 stop bits | `invalid_argument` |
| Gpio consumer above 31 characters, debounce negative or above 2^32 - 1 microseconds (about 71 minutes) | `invalid_argument` |
| Path that is not a serial port or not a gpio chip, line past the last one, `write` on an input, `wait_edge` without edge | `invalid_argument` |
| No such port or chip | `not_found` |
| No right on the port or the chip | `permission_denied` |
| Port or line held by another program | `would_block` |
| Settings the port cannot apply, line that cannot detect edges or debounce | `not_supported` |
| Every call on a platform without serial port or gpio, such as the web | `not_supported` |
| `open` of a port nothing answers behind, such as `/dev/ttyS5` without its hardware | `io_error` |
| Adapter unplugged while open | `closed` |
| `open` of an instance already open | `already_exists` |
| Any other call before `open` | `not_initialized` |

Limits: on Linux programs hold a port with `flock` or `TIOCEXCL`. `open` checks both, then takes both: a program that uses neither is not seen. On Windows, a port the user has no right on also returns `would_block`: the system gives one error for both.

```cpp
#include <array>
#include <chrono>
#include <string>

#include <sihd/sys/SerialPort.hpp>
#include <sihd/sys/linux/GpioLine.hpp>

using namespace sihd::sys;
using namespace std::chrono_literals;

int main()
{
    SerialPort port;
    auto opened = port.open("/dev/ttyUSB0", {.baud_rate = 9600});
    if (!opened)
        return 1;

    const std::string command = "AT\r\n";
    auto written = port.write(command, 1s);
    std::array<char, 256> buffer {};
    auto received = port.read(buffer.data(), buffer.size(), 1s);
    if (!written || !received)
        return 1;

    linux_::GpioLine button;
    auto requested = button.open_input("/dev/gpiochip0",
                                       17,
                                       {.active_low = true,
                                        .bias = linux_::GpioLine::Bias::pull_up,
                                        .edge = linux_::GpioLine::Edge::rising,
                                        .debounce = 10ms});
    if (!requested)
        return 1;
    auto press = button.wait_edge(30s);
    return press ? 0 : 1;
}
```

Adapted from `modules/sys/test/linux/TestSerialPortLinux.cpp` and `TestGpioLine.cpp`.

`DevSerial` puts a serial port in a `core` device tree. The bytes received are written to `rx`, the bytes written to `tx` are sent, `connected` tells whether the port is usable. `rx` and `tx` are resizable byte channels of `buffer_capacity` (4096) that notify on every write. Its conf keys are `device`, `baud_rate`, `data_bits`, `parity` (`none`, `odd`, `even`), `stop_bits` (`one`, `two`), `flow_control` (`none`, `hardware`, `software`), `poll_timeout` (100 ms, the longest a stop waits for the reader), `write_timeout` (1000 ms, what a write of `tx` does not send by then is dropped and logged) and `buffer_capacity`. Their setters throw `std::logic_error` while the device runs, `set_write_timeout` aside: it applies at once. A port that does not open fails the start. An unplugged port sets `connected` to false and is not reopened: stop the device, then start it again.

## D-Bus service

`linux_::dbus::ObjectServer` (`sihd/sys/linux/dbus/ObjectServer.hpp`, or everything through `sihd/sys/linux/dbus.hpp`) turns a connection into a service visible from `busctl` or `gdbus`. It starts no thread: your loop calls `Message::receive` and passes each message to `handle`, which answers the method calls and gives back everything else (signals, `NameLost`, replies).

It answers on its own:

- `org.freedesktop.DBus.Peer` on any path, and `org.freedesktop.DBus.Introspectable` on objects and on their parent paths, so `busctl tree` can walk down from `/`.
- `org.freedesktop.DBus.Properties` on objects: `Get`, `GetAll` and `Set`. A property without `get` is write only, one without `set` read only. A successful `Set` emits `PropertiesChanged` unless `emits_changed` is false. Call `emit_properties_changed` for values changed elsewhere: it reads each one through its `get`. While a `get` runs `add_object` and `remove_object` refuse with `invalid_argument`; a handler or a `set` can use them.
- `org.freedesktop.DBus.ObjectManager` at each `add_object_manager` path, until `remove_object_manager`: `GetManagedObjects`, plus `InterfacesAdded` / `InterfacesRemoved` from `add_object` / `remove_object`.
- The errors `UnknownObject`, `UnknownInterface`, `UnknownMethod`, `UnknownProperty`, `PropertyReadOnly`, and `InvalidArgs` when the arguments do not match the declared signature, so a handler can trust its argument types.

A call without interface header reaches the object's method of that name, or else the standard one (`Ping`, `Introspect`, `Get`...).

Every step can be written by hand, with shortcuts for the usual cases: `Call::argument<T>()` reads the first argument, `Call::reply(value)` answers one value, `Property::read_only<T>(name, getter)` and `Property::bound(name, value)` declare a property whose signature follows `T`, `Property::constant(name, value)` one that never changes nor signals a change, its signature following the `Value`. Several arguments or values, containers and other signatures go through `Iter`, `method_return` and `Appender`.

A method handler receives a `Call`:

- Returning success without answering sends an empty reply.
- Returning an error answers through `Call::fail`: `invalid_argument` is `InvalidArgs`, `permission_denied` is `AccessDenied`, `not_supported` is `NotSupported`, `timeout` is `TimedOut`, any other code is `Failed`. A client reads these names back as the same codes. For another error name, build the reply with `error_return` and pass it to `Call::send`.
- Moving the `Call` out of the handler defers the answer: `Call::send` then works from any thread while the connection lives. A `Call` dropped unanswered answers `Failed`, so the client never waits for its timeout.
- Nothing is sent when the caller set `set_no_reply`.

A service that calls back while answering (an agent, a profile) needs its peer served during the call: `call(request, timeout)` sends the request and answers the method calls reaching the objects until its reply arrives, matched by `Message::serial` / `reply_serial`. Other messages received meanwhile are dropped, so the connection should carry nothing else.

Everything else in `ObjectServer` stays on the loop thread.

```cpp
#include <atomic>
#include <string>
#include <utility>

#include <sihd/sys/linux/dbus.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/time.hpp>

using namespace sihd::util;
using namespace sihd::sys::linux_::dbus;

Result<void> serve(const std::atomic<bool> & stop)
{
    Connection connection;
    auto opened = connection.open(Bus::session);
    SIHD_UNEXPECTED_RETURN(opened);

    std::string name = "initial";
    ObjectServer server(connection);
    auto added = server.add_object(
        "/org/example/Echo",
        {ObjectServer::Interface {
            .name = "org.example.Echo",
            .methods = {ObjectServer::Method {
                .name = "Echo",
                .in = {{"text", "s"}},
                .out = {{"echoed", "s"}},
                .handler = [](ObjectServer::Call & call) -> Result<void> {
                    auto text = call.argument<std::string>();
                    SIHD_UNEXPECTED_RETURN(text);
                    return call.reply(*text);
                },
            }},
            .properties = {ObjectServer::Property::bound("Name", name)},
            .signals = {},
        }});
    SIHD_UNEXPECTED_RETURN(added);

    // objects first: a call can come in as soon as the name is owned
    auto owned = connection.request_name("org.example.Echo");
    SIHD_UNEXPECTED_RETURN(owned);

    // another thread stops the loop with stop = true then connection.interrupt()
    Message message;
    while (!stop)
    {
        auto received = message.receive(connection, Duration(time::sec(1)));
        SIHD_UNEXPECTED_RETURN(received);
        if (!*received)
            continue;
        auto other = server.handle(std::move(message));
        SIHD_UNEXPECTED_RETURN(other);
        if (other->has_value() && (*other)->member() == "NameLost")
            break;
    }
    return connection.release_name("org.example.Echo");
}
```

The handler and the property come from `modules/sys/test/linux/TestDBusObjectServer.cpp`, the name handling in the loop is not under test.

To check it from a shell:

```bash
busctl --user introspect org.example.Echo /org/example/Echo
```

```bash
busctl --user call org.example.Echo /org/example/Echo org.example.Echo Echo s hello
```

To clean up after clients that disappear, subscribe to `NameOwnerChanged` with `add_match(signal_rule("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged"))`: the signal comes back from `handle`, and its third argument is empty once the name is gone. To restrict a method per caller, read `Connection::credentials(call.message().sender(), timeout)` in the handler, on the loop thread.

### Deploying a service

The session bus lets any connection own a name. To start the service on demand, install an activation file named after the bus name, `/usr/share/dbus-1/services/org.example.Echo.service`:

```ini
[D-BUS Service]
Name=org.example.Echo
Exec=/usr/bin/echo-service
```

The system bus refuses every name without a policy, and `request_name` then fails with `permission_denied`. Install `/usr/share/dbus-1/system.d/org.example.Echo.conf`:

```xml
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <policy user="echo">
    <allow own="org.example.Echo"/>
  </policy>
  <policy context="default">
    <allow send_destination="org.example.Echo"/>
  </policy>
</busconfig>
```

Run it as a systemd unit that counts as started once the name is owned, `/usr/lib/systemd/system/echo.service`:

```ini
[Unit]
Description=Echo service

[Service]
Type=dbus
BusName=org.example.Echo
ExecStart=/usr/bin/echo-service
User=echo
Restart=on-failure

[Install]
WantedBy=multi-user.target
```

To also start it on demand, install `/usr/share/dbus-1/system-services/org.example.Echo.service`:

```ini
[D-BUS Service]
Name=org.example.Echo
Exec=/bin/false
User=echo
SystemdService=echo.service
```

## Testing

On Linux, `make itest m=sys` runs the test binary under `umockdev-wrapper`, as [`usb`](usb.md#testing) does. `test/linux/FakeGpioChip` then serves a fake `/dev/gpiochip0`: `TestGpioLineFake` checks what a line request asks the kernel, reads and writes its value and receives edges. Without `umockdev`, in a cross build or with a sanitizer, these tests skip. `TestSerialPortLinux` uses a pseudo terminal, which has no parity and no wire: parity, flow control and real baud rates need an adapter. On Windows only the `open` errors are tested: `read`, `write`, `drain` and `discard` have no automated test.

## Scripting

Exposed to Lua (`LuaSysApi`) and Python bindings. `SerialPort` and `linux_::GpioLine` are not. `DevSerial` is bound in both; in Lua it derives from the core `Device` and is registered apart, by `LuaSysApi::load_devices` after `LuaCoreApi::load`.
