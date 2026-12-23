# net

Socket networking over IP and Unix domain sockets. It provides address handling, raw sockets, TCP, UDP, TLS over TCP, ICMP ping, DNS resolution, network interface enumeration and connection detection: link kinds, routes, VPN tunnels, DNS servers and change monitoring. Most network classes are `Named` services that can be run through the service lifecycle and observed through `Handler` callbacks, and the `Device*` wrappers expose them as `core` devices.

| | |
|---|---|
| Depends on | `crypto` |
| External libraries | openssl (through `crypto`, for TLS); iphlpapi on Windows |
| Platforms | all except web (Emscripten) |
| Build | `make m=net` |
| Header | `#include <sihd/net/TcpClient.hpp>` (one header per class, namespace `sihd::net`) |

## Capabilities

### Addresses

- `IpAddr`: IPv4/IPv6 endpoint (host, port, `sockaddr`). Built from `(host, port)`, from a `sockaddr*`, with `IpAddr::localhost(port, ipv6)`, or from raw `in_addr`/`in6_addr` bytes with `IpAddr::from_bytes(family, data, size)`. Key methods: `str`, `hostname`, `fetch_hostname`, `has_ip`, `empty`, `addr`, `addr_len`, `subnet`, `set_subnet_mask`, `is_same_subnet`.
- `Subnet`: netmask, network, host range and broadcast of an `IpAddr`, as returned by `IpAddr::subnet()`.
- `ip::` helpers: `is_valid_ip`, `is_private_host`, `public_addresses`, `to_str` (for `sockaddr` variants), `mac_str` (`AA:BB:CC:DD:EE:FF`), `domain` / `socktype` / `protocol` name conversions and their `*_str` counterparts, `is_valid_netmask`.

### Sockets

- `Socket`: wrapper over a file descriptor (IPv4, IPv6, Unix). Opens with `open`, then `bind`, `connect`, `listen`, `accept`, `send`/`send_all`, `receive`, `send_to`/`receive_from`, and `*_unix` variants. `shutdown` closes both directions, `shutdown_send` half-closes: the peer reads end of stream and can still send (`TlsSocket` sends its close_notify first); `shutdown_receive` stops reading: `receive` then reads end of stream on every platform, while sending still works (on Windows, data still arriving resets the connection). Static and member option setters/getters: TCP nodelay, blocking, reuse address/port, keepalive, broadcast, TTL, buffer sizes, recv and send timeouts, bind to device. Multicast: `join_multicast`, `leave_multicast` (`iface` is the interface address for an IPv4 group, its name for IPv6, on Windows the adapter name `NetInterface` reports; an unknown one is `not_found`), `set_multicast_ttl`, `set_multicast_loop`. Opened and accepted sockets are close-on-exec: a spawned process does not inherit them.
- `TlsSocket`: `Socket` with TLS. `set_tls_context`, `set_tls_server_name`, `tls_accept`, `tls_accept_step`, `tls_active`, `tls_peer_certificates`.
- `TlsConnection`: low-level TLS session on a `Socket`. `init`, `connect`, `accept`, `accept_step`, `read`, `write`, `session`, `set_session` (resumption), `peer_certificates` (the verified chain, peer first, trust anchor last: an error when the handshake did not verify it), `shutdown`. When the context verifies the peer, `connect` is `invalid_argument` without `set_server_name` first. `TlsSocket` names the peer IP by default: over a unix socket, call `set_tls_server_name`.

### TCP

- `TcpClient`: `INetReceiver` and `INetSender`, `Observable<INetReceiver>`, runnable as a blocking service. `open_socket`, `connect`, `reconnect`, `open_and_connect` (IP or Unix path), `send`, `send_all`, `receive`, `poll`, `set_poll_timeout`, `set_recv_timeout` and `set_send_timeout` (re-applied on each connect, 0 for none), `set_tls_context`.
- `TcpServer`: `INetServer` and blocking service. `open_and_bind` (IP or Unix path), `accept_client`, `set_server_handler`, `set_queue_size`, `set_poll_limit`, `add_client_read` / `add_client_write` and their `remove_*` counterparts. After a failed accept (no descriptor left), the server stops watching its listener for 100 ms.
- `BasicServerHandler`: `INetServerHandler` that tracks clients (`Client`) and their read, write and new-connection activity. Configuration: `set_max_clients`, `set_idle_timeout`, `set_tls_accept_timeout`, `set_tls_context`. Operations: `send_to_client`, `remove_client`, `clients`, `client`, `client_by_id`, `client_count`. Each `Client` gets an `id` that the handler never gives again, unlike its fd that a new client may reuse. It serves at most 512 clients by default. No idle timeout is set by default: silent clients keep their slot, so call `set_idle_timeout` (milliseconds) on a server open to untrusted peers. A client is also dropped past its `read_deadline` (none by default). A dropped client is reported in `read_activity` with an empty `read_array`.

### UDP

- `UdpSender`: `INetSender`. `open_and_connect` then `send` / `send_all`, or `send_to` / `send_to_all` for an address per call.
- `UdpReceiver`: `INetReceiver`, observable, runnable as a blocking service. `open_and_bind`, `set_reuseaddr` (false by default: the port is exclusive; set it before binding to share a port, as multicast receivers do), `receive` (with or without sender address), `poll`, `set_poll_timeout`.

### Log shipping

A sihd app sends its logs to a collector, another sihd app that logs them as its own: syslog-style, over the sihd [logger record protocol](../protocols/logger-record.md). Real syslog is `sys::LoggerSystem`.

- `LoggerRecord`: one log record on the wire, built from a `LogInfo` and a message, which it views: the record must not outlive them. `encode`, `encoded_size` and `encode_to` (into a buffer of `encoded_size` bytes), `decode` into an existing record, which a failure leaves as it was (`not_supported` for another version, `invalid_argument` for a malformed record; the decoded texts view the decoded bytes); the `LoggerRecord(bytes)` constructor throws instead. `log_info` (the sender's source, level, time and thread name; the thread id is the caller's).
- `LoggerEndpoint`: where a writer sends or a reader listens: `set_host` (an IP literal, no name resolution) and `set_port`, or `set_unix_path`, never both; each setter returns an `invalid_argument` error. `ip_addr`, `str`.
- `LoggerWriterTcp`, `LoggerWriterUdp` (base `ALoggerWriter`): sinks sending each record to their endpoint, `set_host` + `set_port` or `set_unix_path`. Factory names `LoggerWriterTcp` and `LoggerWriterUdp`, conf keys `host`, `port`, `unix_path`, `reconnect_interval`, `connect_timeout`, `send_timeout` (milliseconds). They connect when configured, then on a `log` after `reconnect_interval` (1000) once a connection or a send failed: a record logged meanwhile is dropped. A connect and a send each wait at most `connect_timeout` and `send_timeout` (1000, both positive) since `log` runs under the `LoggerManager` lock; `"async": true` in a `CliApp` sink entry takes them off the logging thread. A configuration that cannot connect logs a warning; past it, an unconfigured writer and each outage print one `LoggerManager::sink_warning` line. `is_connected`.
- `LoggerReaderTcp`, `LoggerReaderUdp`: blocking services serving `set_host` + `set_port` (0 picks a port, `local_port` once ready) or `set_unix_path`, conf keys `host`, `port`, `unix_path`. Each record received is logged through `LoggerManager::log`: the local level, filters and sinks apply to it. A writer of the same process must not send what its reader logs back (`LoggerFilter` on the thread or the source). Control bytes in the received source, thread name and message are logged as `\xNN`. A TCP record past `max_record_size` drops its client. `LoggerReaderTcp` also drops a client that has not finished a record within `set_record_timeout` (milliseconds, 30 s by default, conf `record_timeout`), and the client that takes the unfinished records of all clients past `set_max_pending_size` (64 MiB, conf `max_pending_size`); 0 disables either bound. A silent client with no unfinished record is never cut; a malformed record or datagram is skipped with a warning.
- Unix sockets: Windows has no unix datagram socket, so `LoggerWriterUdp` and `LoggerReaderUdp` take an IP endpoint there; wine runs no unix stream socket either.

### ICMP

- `IcmpSender`: raw ICMP echo sender. `open_socket` (IPv4/IPv6; `open_socket_unix` is `not_supported`), then `set_type`, `set_code`, `set_ttl`, `set_id`, `set_seq`, `set_data_size`, `send_to`, `poll`. `response()` returns the last `IcmpResponse`.
- `Pinger`: observable ping driver on top of `IcmpSender`. Configure with `set_timeout`, `set_interval`, `set_ping_count`, `set_ttl`, `set_client` (its port is ignored). Results in `event()` (`PingEvent`) and `result()` (`PingResult`, with `packet_loss` and `str`).

### DNS

- `dns::find`: resolve a host to an `IpAddr` (IPv4 by default, IPv6 with the flag).
- `dns::lookup`: all `DnsEntry` results (address, socket type, protocol) and canonical hostname, as `DnsLookup`.
- `dns::lookup_async`: same as `lookup`, returning a `std::future`.
- `dns::servers(resolver_timeout)`: the name servers the system resolver queries, as `DnsServer` (`addr`, `interface_name`, empty for a server of every interface).
  - Linux: `/etc/resolv.conf`. A `fe80::1%wlan0` entry carries its interface. When resolv.conf only lists the systemd-resolved stub (127.0.0.53/54), the real servers come from `org.freedesktop.resolve1` over dbus, per interface, within `resolver_timeout` (`dns::default_resolver_timeout`, 2 s).
  - Windows: the DNS servers of every adapter that is up.
  - Android: `not_supported` (netd resolves, there is no resolv.conf).

### Interfaces

- `NetInterface`: one network interface. `NetInterface::get_all_interfaces()` returns them keyed by name (the friendly name on Windows). Accessors:
  - `name`, `mac_addr`, `index`, `mtu`, `link_speed_bps` (0 when unknown);
  - `addresses()`: every address of the interface as `Address` (`addr`, `netmask`, `extra_addr`), secondary IPv4 addresses included: Linux reports those under an `eth0:1` label, which joins `eth0` instead of becoming an interface. `addr4`/`netmask4`/`addr6`/`netmask6` and `extra_addr4`/`extra_addr6` (point-to-point or broadcast) keep only the last primary address of each family;
  - `kind()`: `NetInterface::Kind` among `loopback`, `ethernet`, `wifi`, `cellular`, `tunnel`, `ppp`, `bridge`, `unknown`, with `kind_str`;
  - `hardware()`: true when a physical device backs the link, false for loopback, tunnels, bridges, veth, TAP;
  - flag queries such as `up`, `running`, `loopback`, `broadcast`, `point2point`, `promisc`, `supports_multicast`.
- How `kind` and `hardware` are detected:
  - Linux: `/sys/class/net/<name>`. `tun_flags` means tunnel (tun and tap), then `DEVTYPE` in `uevent` (`wlan`, `wwan`, `bridge`, `wireguard`, `ovpn`, `ppp`), then the ARPHRD `type`. `hardware` is the `device` link. sysfs shows the network namespace it was mounted from: when its `ifindex` does not match the link, `kind` stays `unknown` (a loopback keeps `loopback`, from its flag), `hardware()` is false and `mtu`/`link_speed_bps` are 0.
  - Windows: `IfType` (71 wifi, 6 ethernet, 243/244 cellular, 23 ppp, which also covers the built-in VPN, 131 and 53 tunnel, the latter declared by wintun, WireGuard-NT, TAP-Windows6 and ovpn-dco). `hardware` is `HardwareInterface` from `GetIfEntry2`. Not verified on a real Windows: Wine reports `HardwareInterface` for everything but loopback, and the IfType of Hyper-V vEthernet or AnyConnect adapters is unknown.
  - Android apps cannot read sysfs (AOSP sepolicy, not verified on a device): every kind but loopback is `unknown`, `hardware()` is false, mtu and speed are 0.

### Vendor names

- `OuiRegistry`: the IEEE MA-L registry, read at runtime and never embedded. `load(path)` reads an IEEE `oui.txt`: `/usr/share/hwdata/oui.txt` on most Linux systems, or the file the IEEE publishes at `https://standards-oui.ieee.org/oui/oui.txt`. A malformed `(hex)` line, or a file without any, is `invalid_argument` and keeps the registry loaded before. The constructor taking a path loads it or throws `std::runtime_error`.
- `vendor(address)`: the organization owning the first 3 octets of 6 bytes, or of the `AA:BB:CC:DD:EE:FF` text in either case (`NetInterface::mac_addr()`, a bluetooth address). Empty for an unknown OUI, a malformed text, a locally administered address (bit 0x02 of the first octet: randomized addresses) or a group address (bit 0x01).
- The 28 and 36 bits blocks (MA-M, MA-S) are not read.

### Routes

- `route::find(destination)`: the `Route` the system picks for a destination: `interface_name`, `gateway` (empty for an on-link route), `source` (the local address used) and `metric`. Policy routing applies, so a wg-quick tunnel (fwmark rules) or an OpenVPN `def1` tunnel (0/1 + 128/1 routes) shows up here. A link-local IPv6 destination with a scope id is looked up on that link. `not_found` when the destination is unreachable.
- `route::defaults_ipv4()` / `route::defaults_ipv6()`: every default route of the family, every routing table included, lowest metric first.
- `metric` is the effective one: the route metric plus the interface metric on Windows. Linux IPv4 lookups do not report it: `find` leaves it at 0 there.
- Linux: rtnetlink, no bind, so an Android app can use it. Windows: `GetBestInterfaceEx` + `GetBestRoute2` and `GetIpForwardTable2`.

### Monitoring

- `NetMonitor`: `Observable<NetMonitor>` and `IRunnable`, shaped like `sys::FileWatcher`. `open()` subscribes to the system notifications (`already_exists` once open) and `run()` returns false before it; the run-timeout constructor only sets the timeout.
- `run()` waits up to the run timeout (`set_run_timeout`, 100 ms by default), drains every pending change into `events()` and, only when something changed, notifies the observers once, on the calling thread. `events()` holds the changes of the last run only. It returns false only when reading the notifications failed. Run it in a loop or a `StepWorker`.
- `NetMonitorEvent`: `type` (`link`, `address`, `route`, `overflow`), `removed`, `interface_name` and the `address` of an address event. An `overflow` event means notifications were dropped: re-read everything. A connection change sends a burst of events, so re-query `route::find` on them instead of tracking each one. `interface_name` names the link. On Linux the monitor keeps the names of the links it knows, listed at construction then followed by the link events, so the addresses and routes a removed link takes along keep its name. Elsewhere it is the name the system still knows, empty when it can no longer be resolved.
  - Linux: rtnetlink multicast groups (an Android app may not bind them: `open()` fails).
  - Windows: `NotifyIpInterfaceChange`, `NotifyUnicastIpAddressChange` and `NotifyRouteChange2`. Wine accepts them but never notifies.

### Netlink (Linux)

- `sihd/net/linux/netlink.hpp`: the netlink socket behind routes and monitoring, public for other families (`wifi` drives nl80211 with it). `linux_::netlink::Netlink` (`open`, `subscribe`, `set_nonblocking`, `request`, `receive`), `Request` (`set_header`, `add_attribute`, `add_u32`, `add_string`), and `Message` / `Attribute` read through free decoders (`header`, `attributes`, `nested`, `u8`, `u16`, `u32`, `str`, `ip`).

### Tun relay (Linux, Android)

The way to capture packets on Android without root: libpcap needs `CAP_NET_RAW`, an app gets a tun from `VpnService` instead, and everything routed into the tun must be relayed or the phone loses its network.

- `sihd/net/Tun.hpp`: `Tun`, one `read` or `write` = one IP packet, no link header; `read` gives `would_block` when no packet is pending, `wait_readable(timeout)` waits for one (false on timeout). `open(name)` (1 to 15 characters) creates the interface without address:
  - Linux: `/dev/net/tun`, needs `CAP_NET_ADMIN`, the interface stays down; `adopt(fd)` (or the constructor taking the descriptor, which throws) and `fd()` (`not_supported` on Windows) adopt the non-blocking descriptor `VpnService.Builder.establish()` hands;
  - Windows: loads `wintun.dll` (shipped beside the program, from wintun.net) and needs admin rights; a missing DLL is `not_found`, a full ring `would_block`.
- `sihd/net/linux/TunRelay.hpp`: `linux_::TunRelay`, a blocking service that takes a `Tun` (`set_tun`) and terminates the flows it reads on real sockets:
  - UDP: one connected socket per flow, dropped after `set_udp_timeout` (60 s) of silence;
  - `set_max_flows` (512) caps the flows of each protocol: beyond it a new UDP flow replaces the one silent for the longest time, a new TCP one is answered with RST;
  - at most 64 packets are read per poll event, so that one flood does not starve the other flows;
  - TCP: the relay answers the handshake once its own connect succeeds (RST when it fails or outlasts `set_connect_timeout`, 10 s), acknowledges what the socket accepted (the app retransmits the rest) and announces a closed window while the socket is full, acknowledges keepalives and old segments, segments the replies at the app MSS inside the app window, retransmits after `set_retransmit_timeout` (1 s, doubled, 8 tries), probes a closed window on the retransmit backoff until it reopens, forwards half-closes and resets, and drops a flow idle for `set_tcp_timeout` (1 h);
  - no window scaling, SACK or timestamps are announced: the app window stays under 64 KiB, enough for a local tun;
  - ICMP, IPv4 fragments and IPv6 extension headers are not relayed;
  - `set_mtu` (1500) sets the MSS announced to the apps.
  - the service stops when the tun ends or is down: a revoked Android VPN leaves its tun down, its writes then fail with `EIO`; another refused write only loses that packet. `start` again after `set_tun` relays a new tun; every setter returns false while it runs.
- Observers see every packet: `packet()` and `direction()` (`from_tun`: as the app sent it, `to_tun`: a reply whose TCP header is the relay's, not the remote peer's).
- The relay sockets must not route back into the tun: on Android the app excludes itself with `addDisallowedApplication(packageName)`, the test puts the tun in another network namespace.
- `pcap` ships the Android demo, `vpn_capture`, that writes a pcap file from it.

### Recipes

- Main connection: `route::find` towards any public address, then look its `interface_name` up in `get_all_interfaces()`. The library picks no address: the caller chooses one.
- VPN:
  - full tunnel: the main connection is a `tunnel` or `ppp` link;
  - split tunnel: a running `tunnel` or `ppp` link exists while the main connection is another link;
  - the uplink under a full tunnel is the first default route on a link that is neither;
  - `hardware()` alone is no VPN sign: bridges, veth and container links have no hardware either.
- DNS leak: `route::find(server.addr)` for each `dns::servers()` entry gives the link its queries take.
- Limits:
  - policy-based IPsec (strongSwan without an xfrm interface) creates no link and no route: it is invisible here;
  - a VPN adapter reported with another IfType on Windows (Hyper-V-like virtual ethernet, AnyConnect) is not recognized;
  - a captive portal or a dead internet access needs a real probe (an HTTP request, `Pinger`).
- `net_interfaces_demo` prints all of it, and `net_interfaces_demo watch` prints the changes.

### Abstractions

- `INetSender`: `send`, `send_all`, `close`.
- `INetReceiver`: `receive` (with or without `IpAddr`), `close`.
- `INetServer`: `accept_client` and client read/write registration, implemented by `TcpServer`.
- `INetServerHandler`: callbacks for the server loop: no activity, activity, new client, client read, client write, after activity.

### Devices

- `DevTcpClient`, `DevTcpServer`, `DevUdpSender`, `DevUdpReceiver`: `core::Device` wrappers. They are configured with `set_host`, `set_port`, `set_unix_path`, `set_buffer_capacity`, `set_poll_timeout`, and connect to channels (`handle(Channel *)`) or to a `INetReceiver`/`BasicServerHandler`.
- `DevTcpServer` channels: `rx` (the raw payloads of every client) and `tx` (a raw payload sent to every client) keep the data pure, to plug in anything. `rx_from` and `tx_to` carry an encoded `ClientFrame`: the client id then the payload, `rx_from` for each payload a client sends and `tx_to` to send to one client. A `tx_to` frame for a client that left is dropped and logged, never sent to a later client. `connected` and `disconnected` (`ULONG`) give the id of each client that comes or leaves, `client_count` the clients served. Data larger than `buffer_capacity` is written in several pieces, and the data a client sends before closing is written too. `stop` closes every client. `rx` and `tx` of the TCP and UDP devices notify every write, identical payloads included. `DevUdpReceiver` needs a host and a port; a datagram larger than `buffer_capacity` is truncated to it and logged as a warning.
- `ClientFrame(client_id, payload).encode()` builds a frame and `decode(frame)` reads one into a `ClientFrame()`, keeping it on failure (the `ClientFrame(frame)` constructor throws instead) (`header_size` bytes of id in host byte order, then the payload), with `client_id()` and `payload()`: an `ArrCharView` into the decoded frame, so a frame builds from a plain string and `payload().str()` gives the text back. `decode` is `invalid_argument` for a frame shorter than its header.

## Example

```cpp
#include <sihd/net/UdpReceiver.hpp>
#include <sihd/net/UdpSender.hpp>
#include <sihd/util/Array.hpp>

using namespace sihd::net;

void udp_send_and_receive()
{
    UdpReceiver receiver("udp-receiver");
    UdpSender sender("udp-sender");
    sihd::util::ArrInt message = {1, 2, 3, 4, 5, 6};
    sihd::util::ArrInt received(message.size());

    if (!receiver.open_and_bind(IpAddr::localhost(4242)).has_value())
        return;
    if (!sender.open_and_connect(IpAddr::localhost(4242)).has_value())
        return;
    if (sender.send_all(message).has_value() && receiver.poll(1000))
        receiver.receive(received);
    receiver.close();
    sender.close();
}
```

Adapted from `modules/net/test/TestUdp.cpp`.

```cpp
#include <sihd/net/IpAddr.hpp>
#include <sihd/net/NetInterface.hpp>
#include <sihd/net/route.hpp>

using namespace sihd::net;

bool goes_through_vpn(const IpAddr & destination)
{
    auto interfaces = NetInterface::get_all_interfaces();
    auto found = route::find(destination);
    if (!interfaces || !found || !interfaces->contains(found->interface_name))
        return false;
    const NetInterface & link = interfaces->at(found->interface_name);
    return link.kind() == NetInterface::Kind::tunnel || link.kind() == NetInterface::Kind::ppp;
}
```

Adapted from `modules/net/test/linux/TestNetNamespace.cpp` and `modules/net/demo/net_interfaces_demo.cpp`.

## Scripting

Exposed to Lua (`LuaNetApi`) and Python (`PyNetApi`). Both bind `NetInterface`, `route`, `dns.servers`, `ClientFrame` (`ClientFrame(client_id, array)` in Python, `ClientFrame.new(client_id, array)` in Lua, then `encode()`; `decode(array)` on a `ClientFrame()`; `payload()` gives a copy) and `NetMonitor`, whose `run()` is read through `events()`: no observer crosses into the scripts. Both expose the same `NetInterface` accessors. Python raises `sihd.Error` (a `RuntimeError`) on failures, a refused `NetMonitor.open` included. In Lua, failures raise a bound `Error` (`message`, `code`) that `pcall` catches, the kinds are `NetInterface.Kind`, the event types `NetMonitorEventType`, and the monitor is `NetMonitor()`, then `set_run_timeout` and `open`, which raises when refused; both bind `is_open`.
