# ssh

SSH client and server built on libssh. The client side covers sessions, authentication, remote commands, interactive shells, SSH keys and SFTP file transfer. The server side is a service that accepts connections and delegates auth and channel requests to a handler, with pluggable subsystems for exec, PTY shells, SFTP and in-process functions.

| | |
|---|---|
| Depends on | `sys` |
| External libraries | libssh |
| Platforms | all except Android |
| Build | `make m=ssh` |
| Header | `#include <sihd/ssh/SshSession.hpp>` (one header per class) |

## Capabilities

### Library

- `sihd::ssh::utils`: `init`, `is_initialized`, `finalize` manage the libssh library lifetime. Called internally by the module.
- `WinSize`: terminal size (rows, columns, pixel sizes) for PTY requests and resizes.
- `KeyType`, `SshKey::type_from_name`, `SshKey::type_str`: key algorithm enumeration and conversion. An ECDSA key reports its curve (`EcdsaP256`, `EcdsaP384`, `EcdsaP521`); `Ecdsa` is the value libssh deprecated.

### Client session

- `SshSession`: owns a libssh session. `fast_connect(ConnectOptions)` connects in one call; `new_session`, `set_user`, `set_host`, `set_port`, `set_timeout`, `set_process_config`, `set_ssh_dir` configure it before connecting. The ssh dir holds `config`, `known_hosts` and the keys `auth_key_auto` tries first.
- Authentication: `auth_password`, `auth_key`, `auth_key_file`, `auth_key_auto`, `auth_agent`, `auth_interactive_keyboard`, `auth_none`. Each returns `SshSession::AuthState` (`success`, `denied`, `partial`, `again`).
- Host keys: `check_hostkey`, `update_known_hosts`, `known_hosts`. A host absent from `known_hosts` is refused with `permission_denied`: `set_accept_unknown_host(true)`, or `accept_unknown_host` of `ConnectOptions`, accepts it with a warning. After a refusal the session stays connected: `update_known_hosts` records the key once the user has checked it. A changed key is always refused, even with this option or `StrictHostKeyChecking no` in a config file.
- Channels: `make_channel`, `make_channel_session`, `make_command`, `make_shell`, `make_sftp`. The session must outlive the objects made from it, and they are closed or destroyed before `disconnect` or `new_session`: libssh frees their channels there.
- `disconnect`, `silent_disconnect`, `connected`, `get_banner`.

### Keys

- `SshKey`: `generate(KeyType, parameter)`, `import_pubkey_file`, `import_privkey_file`, `import_pubkey_mem`, `import_privkey_mem`, `export_privkey_file` (mode 0600), `base64`, `is_equal`.

### Channels

- `SshChannel`: low-level libssh channel. Opens sessions, forwards (`open_forward`, `open_forward_unix`, `open_x11`), requests PTY, shell, exec, subsystem or SFTP, and reads and writes with poll and timeout variants. Also `send_eof`, `send_signal`, `exit_status`.

### Commands and shells

- `SshCommand`: runs one remote command. `execute`, `execute_async`, `input`, `wait` (returns the signal error as soon as a signal ends the command), `exit_status`, `core_dumped`, `exit_signal_str`. Output is delivered to `output_handler`, with `is_stderr` set for stderr.
- `SshShell`: interactive shell. `open(x11)`, `read_loop`, `close`.

### SFTP client

- `Sftp`: `open`, `close`, `list_dir`, `list_dir_filenames`, `send_file`, `get_file`, `mkdir`, `rmdir`, `rm`, `rename`, `chmod`, `chown`, `symlink`, `readlink`, `extensions`, `version`.
- `get_file` opens the remote file before the local one: a missing remote file leaves the local file untouched. Both transfers report an error at the close of the written file, a full disk for example. `list_dir` leaves out a name that holds a separator.
- `SftpAttribute`: directory entry with `name`, `is_dir`, `is_file`, `is_link`, `size`.

### Server

- `SshServer`: service that listens for connections. Configure with `set_port`, `set_bind_address`, `set_rsa_key`, `set_ecdsa_key`, `set_authorized_keys_file`, `set_banner`, `set_kex_timeout`, `set_auth_timeout` (30 s to authenticate, 0 disables), `set_max_sessions` (100 clients at once, 0 for no limit), `set_verbosity`, then set a handler with `set_server_handler`. `get_port` returns the bound port. A session gets 3 authentication attempts, then it is dropped (`set_max_auth_attempts`), and holds 256 open channels at most (`set_max_channels`); 0 disables either bound. The four bounds are set before the start: on a running server they throw `std::logic_error`. The authorized keys file is read at each public key attempt, like sshd: comments and blank lines are skipped, and an edit applies to the next client. A key with an option is ignored, except the ones the server satisfies anyway (`no-port-forwarding`, `no-agent-forwarding`, `no-X11-forwarding`, `no-user-rc`): `command=`, `from=`, `restrict` or `cert-authority` would not be applied. The key exchange runs across loop ticks: a client still in it after `set_kex_timeout` seconds is dropped, and stalled clients do not hold the others.
- `ISshServerHandler`: interface for auth decisions, session and channel events, channel data and PTY resize. An exception refuses the request. `announces_pubkey_auth` true (false by default, always announced with an authorized keys file) tells the clients to offer their keys: OpenSSH sends none otherwise. `accepts_channel_data` false makes the client wait; `on_channel_closed` true lets the server free a closed channel (by default it is kept until the session ends).
- `BasicSshServerHandler`: ready-to-use handler. `add_allowed_user`, `add_allowed_pubkey`, optional password and pubkey callbacks (an allowed key or a pubkey callback announces public key authentication), shell, exec and subsystem factory callbacks, `counters`.

### Server subsystems

- `ISshSubsystemHandler`: interface for a channel's handler (`on_start`, `on_data`, `on_resize`, `on_eof`, `on_close`).
- Exec, PTY and function subsystems keep what a full client window refuses and send it on the next polls: the channel closes once all output is written. Each poll forwards a channel's output until its handler has none left, 256 forwards at most.
- `SshSubsystemExec`: runs a command as a process, in fork mode (streamed) or synchronous mode. Shell or direct parse mode. Client data goes to the process stdin; output the client window refuses waits, and the process is no longer read until it is taken. Past 1 MiB of input the process or the pty has not read, the client waits (`set_max_pending_input` of `SshSubsystemExec` and `SshSubsystemPty`, 0 for no limit).
- `SshSubsystemPty`: spawns a shell in a pseudo-terminal bridged to the channel. `is_supported` tells whether PTY is available. A client end of file reaches the shell after the input the pty has not taken yet.
- `SshSubsystemSftp`: SFTP server over a local directory set with `set_root_path`, with path traversal protection. It speaks version 3 and announces no extension, so a client renames with the standard `RENAME`. `READDIR` answers at most 100 entries per reply, without `.` nor `..`, `READ` at most 255 KiB. `OPEN` honours create without truncate, exclusive create and append; `FSETSTAT` applies to the file of a handle, even renamed since; `WRITE` and `CLOSE` report a full disk; the setuid, setgid and sticky bits are never set, a change of owner is refused unless `set_allow_chown(true)`; a fifo is refused; a session holds 256 handles at most (`set_max_open_handles`, 0 for no limit); the error replies carry no path of the host; `REALPATH` answers paths inside the root. Only complete packets are read: a client idle or cut in the middle of a packet does not hold the server.
- `SshSubsystemFunction`: runs a `std::function` on the command string and returns output and exit code, without spawning a process.

## Example

```cpp
#include <sihd/ssh/SshCommand.hpp>
#include <sihd/ssh/SshSession.hpp>
#include <sihd/util/Handler.hpp>
#include <sihd/util/time.hpp>

using namespace sihd::util;
using namespace sihd::ssh;

int run_remote(const std::string & user, const std::string & password, const std::string & host)
{
    SshSession session;
    if (!session.fast_connect({.user = user, .host = host}).has_value())
        return -1;

    SshSession::AuthState auth_state = session.auth_password(password);
    if (!auth_state.success())
        return -1;

    std::string stdout_str;
    Handler<std::string_view, bool> output_handler([&stdout_str](std::string_view buf, bool is_stderr) {
        if (!is_stderr)
            stdout_str += buf;
    });

    SshCommand cmd = session.make_command();
    cmd.output_handler = &output_handler;
    if (!cmd.execute("uname -a").has_value())
        return -1;
    if (!cmd.wait(Duration(time::seconds(5))).has_value())
        return -1;

    return cmd.exit_status();
}
```

Adapted from `modules/ssh/demo/ssh_cmd_demo.cpp`.

## Scripting

Not exposed to Lua or Python.
