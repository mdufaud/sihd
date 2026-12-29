# Modules

SIHD is split into modules. Each module is a library `libsihd_<module>` with headers under `<sihd/<module>/...>` and namespace `sihd::<module>`. Build a subset with `make m=<module>,<module>`; required sihd modules are built automatically.

| Module | Description | Dependencies |
|--------|-------------|--------------|
| [`json`](modules/json.md) | JSON parsing/serialization | simdjson |
| [`util`](modules/util.md) | Base: logging, services, threads, scheduling, observers, CLI, time, containers, named nodes | json, fmt, cli11, pcre2 |
| [`core`](modules/core.md) | Devices, Channels, recording/playback, sampling, monitoring, profiling | util |
| [`sys`](modules/sys.md) | OS abstraction: files, processes, IPC, signals, serial ports, GPIO lines, dynamic loading, device trees from JSON, clipboard, screenshot, input injection, desktop notifications, keyring, sleep inhibition, open files and URIs, users, Linux/Windows-only APIs | core |
| [`crypto`](modules/crypto.md) | Keys, certificates, OCSP/CRL revocation, TLS context, ciphers, digests, password hashes, signatures | sys, openssl |
| [`curl`](modules/curl.md) | libcurl transfer wrapper | util, curl |
| [`smtp`](modules/smtp.md) | Mail composition (MIME, attachments) and sending over SMTP with STARTTLS or SMTPS | curl |
| [`net`](modules/net.md) | Sockets, TCP/UDP/ICMP, TLS, DNS, interfaces, routes, VPN detection, network monitoring | crypto |
| [`http`](modules/http.md) | HTTP/WebSocket server, HTTP client | curl, net, libwebsockets, libuv, zlib, openssl |
| [`mqtt`](modules/mqtt.md) | MQTT 3.1.1 and 5 client over TCP and TLS, broker to channels device | crypto, libmosquitto |
| [`pcap`](modules/pcap.md) | Packet capture, injection, capture files, Android VPN capture | net, libpcap |
| [`csv`](modules/csv.md) | CSV reading/writing, channel recording | sys |
| [`zip`](modules/zip.md) | Archive compression and encryption | sys, libzip |
| [`zlib`](modules/zlib.md) | Deflate/inflate byte streams (zlib, gzip), compression devices | core, zlib |
| [`tui`](modules/tui.md) | Terminal UI components (ftxui) | sys, ftxui |
| [`ssh`](modules/ssh.md) | SSH client and server, SFTP | sys, libssh |
| [`usb`](modules/usb.md) | USB enumeration with descriptors, control/bulk/interrupt transfers, hotplug, Android file descriptors, udev hardware names | sys, libusb |
| [`bt`](modules/bt.md) | Bluetooth Classic and LE on Linux, Windows and Android: adapters, scans, GATT client and server, pairing, RFCOMM and L2CAP sockets, advertising | sys |
| [`wifi`](modules/wifi.md) | Wifi link, access points, scans and connections through NetworkManager, iwd, wpa_supplicant or the Windows WLAN service; passive decoding of captured 802.11 frames | net |
| [`gps`](modules/gps.md) | GPS fixes from NMEA receivers, gpsd and the Windows location service; NMEA 0183 decoding | net |
| [`imgui`](modules/imgui.md) | Dear ImGui runner (GLFW, SDL3, Win32, Android, ncurses / OpenGL3, DirectX11, ncurses) | sys, imgui, opengl |
| [`lua`](modules/lua.md) | Lua bindings (conditional: `lua=1`) | util, lua 5.3, luabridge3 |
| [`luabin`](modules/luabin.md) | Standalone Lua interpreter binary (conditional: `lua=1`) | lua, tui |
| [`py`](modules/py.md) | Python bindings via pybind11 (conditional: `py=1`) | pybind11, python3 |

Dependencies list sihd modules first, then external libraries (fetched with `make dep`).
