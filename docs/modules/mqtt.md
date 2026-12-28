# mqtt

MQTT 3.1.1 and 5 client on libmosquitto, with or without TLS. `MqttClient` is usable alone; `DevMqttClient` publishes `core` channels to a broker and writes the messages received into channels. No broker is included.

| | |
|---|---|
| Depends on | `crypto` (tests: `net`) |
| External libraries | libmosquitto 2.1.4 (vcpkg, with the overlay patches of `site_scons/addon/vcpkg/patches/mosquitto`) |
| Platforms | all but web (no raw TCP) |
| Build | `make m=mqtt` |
| Header | `#include <sihd/mqtt/MqttClient.hpp>`, `#include <sihd/mqtt/DevMqttClient.hpp>` |

## Capabilities

### MqttClient

`MqttClient(client_id, handler)`: the handler outlives the client. An empty `client_id` lets the broker name the client. By default every session is a clean one (see [Kept session](#kept-session)): subscribe again in each `on_connect()`.

| Method | |
|---|---|
| `set_credentials(username, password)` | refused (false) with an empty username |
| `set_tls_context(TlsContext)` | connects with TLS, with a client context of [`crypto`](crypto.md): CA files, client certificate and key are set on it. The certificate of the broker must also name the host given to `connect()`. A context with `set_verify_peer(false)` checks neither. Refused (false) when the context is not initialized |
| `set_will(topic, payload, qos, retain)` | message the broker publishes when the client is lost |
| `set_keepalive(Duration)` | 5 s to 65535 s, 60 s by default |
| `set_protocol(Protocol)` | `Protocol::v311` (default) or `Protocol::v5` |
| `set_session_expiry(Duration)` | 0 (default): clean start, no session. Else MQTT 5 only, see [Kept session](#kept-session). A fraction of a second is rounded up; false for a negative value or one over 4294967294 s |
| `connect(host, port)` | port 1 to 65535. Starts an attempt, dropping without `on_disconnect()` a connection open or pending: `on_connect()` accepts it, `loop()` reports a failed connection or a refusal (`permission_denied` for refused credentials) |
| `loop(timeout)` | does the network work and calls the hooks; `closed` without a connection |
| `publish`, `subscribe`, `unsubscribe` | `closed` without an accepted connection |
| `publish(topic, payload, qos, retain, properties)` | the same with MQTT 5 properties; `not_supported` in 3.1.1 unless they are empty |
| `disconnect()` | asks for the end of the connection; `loop()` sends it |
| `close()` | destroys the connection, calls no hook |
| `is_connected()` | true between the acceptance and the loss |
| `session_resumed()` | true when the last accepted CONNACK said session present, false before any connection. Any thread, `on_connect()` included |

The setters throw `std::logic_error` between a successful `connect()` and `close()`.

`AMqttHandler` hooks: `on_message(message)` (required), `on_connect()`, `on_disconnect()`, `on_subscribe(filter, result)` (a filter refused by the broker is `permission_denied`). The topic and payload of a `Message` are views valid during the hook only; its `properties` are a copy owned by the message. An exception thrown by a hook comes out of `loop()`.

#### MQTT 5

A v5 session is a clean one with no session expiry, as in 3.1.1, unless a session expiry is set. A broker refusing v5 is an error, there is no fallback to 3.1.1.

| From the broker | Result |
|---|---|
| CONNACK refusal | error of `loop()`: bad credentials, not authorized, banned: `permission_denied`; unsupported version: `not_supported`; client identifier not valid: `invalid_argument`; server unavailable or busy: `closed`; others: `io_error` |
| CONNACK without properties (a 3.1.1 broker) | `loop()` fails with `not_supported` |
| SUBACK code of 0x80 or more | `on_subscribe()` gets the code mapped as above, with the reason in the message |
| DISCONNECT | `loop()` fails with the code mapped as above, `closed` otherwise, with the reason; `on_disconnect()` once |
| maximum QoS | `publish()` over it is `not_supported` |
| retain not available | a retained `publish()` is `not_supported` |
| maximum packet size | a larger `publish()` (properties counted) or `subscribe()` is `overflow` |
| PUBACK refusal | nothing: the message is dropped, there is no acknowledgement hook |

#### Message properties

`Properties` (`sihd/mqtt/Properties.hpp`) is given to `publish()` and read in `Message::properties`. An empty field is not sent. The device neither sends nor reads them.

| Field | Use |
|---|---|
| `message_expiry` | the broker drops the message not delivered in this time. Sent in seconds, a fraction rounded up, 1 s to 4294967295 s. A received one is the time left |
| `response_topic` | topic the receiver answers on (request/response); no wildcard |
| `correlation_data` | bytes the receiver gives back with its answer to match it to the request |
| `content_type` | describes the payload, a MIME type by convention |
| `user_properties` | name and value pairs of the application, order kept, a name may repeat |

A value out of these bounds, a text which is not UTF-8 (or holds a NUL, a control character) and a text or data over 65535 bytes are `invalid_argument`. A QoS 1 or 2 message sent again after a reconnection keeps its properties, expiry unchanged.

```cpp
#include <string_view>

#include <sihd/mqtt/MqttClient.hpp>
#include <sihd/util/time.hpp>

using namespace sihd::mqtt;
using namespace sihd::util;

// the client uses Protocol::v5 and is connected
Result<void> request(MqttClient & client)
{
    Properties properties;
    properties.message_expiry = Duration(time::sec(30));
    properties.response_topic = "replies/sensor";
    properties.correlation_data = {0x00, 0x2A}; // request id 42 on two bytes, chosen by the application
    properties.content_type = "application/json";
    properties.user_properties = {{"unit", "celsius"}};

    return client.publish("sensors/one", std::string_view("{}"), Qos::at_least_once, false, properties);
}
```

#### Kept session

With a session expiry (MQTT 5 only, off by default) the client asks for no clean start: the broker keeps the subscriptions of the `client_id` after the connection ends, a `disconnect()` or a `close()` included, and keeps the messages they receive meanwhile, to send them on the next connection. They may arrive right after the CONNACK, before any SUBACK.

- `connect()` is `invalid_argument` with an empty `client_id`, `not_supported` in 3.1.1.
- The `client_id` must be unique and stable: it names the session.
- Only QoS 1 and 2 messages are kept: subscribe with one of them.
- The broker decides: it may keep the session for less than asked, or not at all. `session_resumed()` tells whether it gave it back.
- A subscription the application no longer makes stays in the session until it expires, and keeps receiving.
- The session is on the broker only. Messages the broker has not acknowledged when the client is closed are lost, as is a QoS 2 message half received then.

#### Threads

- `connect()`, `loop()` and `close()` belong to one owner thread, and throw `std::logic_error` when called from a hook.
- `publish()`, `subscribe()`, `unsubscribe()`, `disconnect()` and `is_connected()` may be called from any thread, hooks included.
- A `disconnect()` made while `connect()` runs abandons the attempt: `connect()` returns `closed`, and the unacknowledged messages of an earlier connection are kept.
- Hooks run on the thread calling `loop()`.

#### Publish guarantees

- A success means the message is queued or sent, never that the broker has it: there is no acknowledgement hook.
- Without an accepted connection, `publish()` is `closed` and nothing is queued.
- QoS 1 and 2 messages not yet acknowledged stay on the client after a loss and are sent again by the next `connect()`. `close()` and the destructor drop them.
- A QoS 1 or 2 `publish()` made while the link is dropping can succeed: the message is then sent on the next connection.

### DevMqttClient

| Channel | Direction | Content |
|---|---|---|
| `connected` | output, bool | true while the broker has accepted the connection |
| one per `add_subscription(name, filter)` | output, bytes | payload of each message matching the filter |
| every other link | input | its raw bytes are published on `<publish_prefix>/<name>`, on `<name>` without a prefix |

`add_subscription` is called before `init`, else it throws `std::logic_error`. It returns false for an invalid filter, a name already used, the name `connected`, an empty name, a `$share/...` filter, or a filter overlapping another one. An output linked to an existing channel writes that channel, which must be resizable with a capacity of at least `buffer_capacity`: `start` fails otherwise.

| Conf | Default | |
|---|---|---|
| `host` | none, required | |
| `port` | 1883 | 1 to 65535 |
| `client_id` | empty | |
| `username`, `password` | empty | no credentials without a username |
| `ca_file` | empty | TLS when set: the broker's certificate is verified against this file and the default CAs of the system; no client certificate |
| `protocol` | `3.1.1` | `3.1.1` or `5` |
| `session_expiry` | 0 | milliseconds, 0: no session. Else `protocol` `5` and a `client_id`, or `start` fails |
| `keepalive` | 60000 | milliseconds, 5000 to 65535000 |
| `qos` | 0 | of the publications and the subscriptions |
| `publish_prefix` | empty | |
| `buffer_capacity` | 4096 | bytes of an unlinked output |
| `connect_timeout` | 5000 | milliseconds for the connection and every subscription answer |
| `reconnect_interval` | 1000 | milliseconds |

The setters, `set_conf` included, throw `std::logic_error` while the device is running, and change nothing.

- `start` blocks until the broker has accepted the connection and answered every subscription. An unreachable broker, refused credentials or a refused filter make it fail.
- After a good start, a loss sets `connected` to false. The device retries every `reconnect_interval` and subscribes again. An attempt exceeding `connect_timeout` is dropped by the next one; the unacknowledged QoS 1 and 2 messages are kept. A filter refused then is logged and the device keeps running.
- With a `session_expiry` ([Kept session](#kept-session)) the device still subscribes again, resumed or not. The messages the broker kept while it was stopped are written to the outputs, possibly before `start` returns. Set `qos` to 1 or 2. A subscription removed from the device stays in the broker's session until it expires: a message it brings is written to the current output whose filter matches its topic, ignored without one, and a broker sending one copy per matching subscription can have that output written twice. When the filters change, use another `client_id` or let the session expire first. Messages not yet acknowledged by the broker when the device stops are lost.
- Outputs are written by the thread of the device, inputs are published by the thread writing them.
- A payload longer than the capacity of the output channel is dropped with a warning.
- An empty payload is valid. An unlinked output is written twice by the same payload received twice; a linked one follows the settings of the channel.

## Limits

- Of MQTT 5, not exposed: topic aliases, subscription identifiers, will properties, payload format indicator, enhanced authentication, reason strings.
- Overlapping filters (`sensors/#` and `sensors/+/temp`) are refused by the device: a broker may send one copy per matching subscription, and a copy cannot be told from a repeated message. Refused in both versions.
- The concrete topic of a message received through a wildcard filter is not exposed: the output carries the payload only.
- `$share/...` shared subscriptions are not supported by the device: `add_subscription` refuses them.
- Outside Windows, `loop()` fails when the process has the socket at a descriptor of 1024 or more (libmosquitto uses `select`).
- Name resolution blocks: `connect()` waits for the resolver, so a `stop` of the device can wait for it too.
- An input written while the device is disconnected is dropped with a warning.
- Typed inputs are published as raw bytes in the endianness of the host.
- Outside Windows, `SIGPIPE` is blocked in the thread while `loop()` runs, so also in the hooks.
- Tested against the fake broker of the tests only.

## Examples

A client publishing one message to the topic it subscribed to.

```cpp
#include <string_view>

#include <sihd/mqtt/MqttClient.hpp>
#include <sihd/util/time.hpp>

using namespace sihd::mqtt;
using namespace sihd::util;

class Echo: public AMqttHandler
{
    public:
        void set_client(MqttClient & client) { _client = &client; }

        void on_connect() override { (void)_client->subscribe("sensors/one", Qos::at_least_once); }

        void on_subscribe(std::string_view, const Result<void> & result) override
        {
            if (result)
                (void)_client->publish("sensors/one", std::string_view("21.5"), Qos::at_least_once);
            else
                (void)_client->disconnect();
        }

        void on_message(const Message &) override
        {
            // the topic and payload of the message are valid here only
            (void)_client->disconnect();
        }

    private:
        MqttClient *_client = nullptr;
};

void run()
{
    Echo handler;
    MqttClient client("example", handler);
    handler.set_client(client);

    if (!client.connect("localhost", 1883))
        return;
    // ends on the disconnect of the handler, on a refusal or on a loss
    while (client.loop(Duration(time::milli(100))))
    {
    }
}
```

The device, with one input and one output.

```cpp
#include <string_view>

#include <sihd/core/Channel.hpp>
#include <sihd/core/Core.hpp>
#include <sihd/mqtt/DevMqttClient.hpp>

using namespace sihd::core;
using namespace sihd::mqtt;
using namespace sihd::util;

void run()
{
    Core core;
    DevMqttClient *mqtt = core.add_child<DevMqttClient>("mqtt");
    Channel *command = core.add_channel_resizable("command", Type::TYPE_BYTE, 1, 64);
    if (!mqtt->set_conf_str("host", "localhost") || !mqtt->add_link("command", "..command")
        || !mqtt->add_subscription("temperature", "sensors/temperature") || !core.init() || !core.start())
        return;

    // published on "command"
    command->write(std::string_view("on"));
    // ... observe mqtt->find_channel("temperature") and mqtt->find_channel("connected")
    core.stop();
    core.reset();
}
```

`modules/mqtt/demo/mqtt_demo.cpp` subscribes or publishes against a broker (`make m=mqtt demo=1`):

```
mqtt_demo --host HOST --port PORT [--user U --password P] [--cafile CA] --subscribe FILTER
mqtt_demo --host HOST --port PORT [--user U --password P] [--cafile CA] --publish TOPIC --message TEXT
```

## Testing

`make itest m=mqtt` runs the unit tests with a fake broker.

## Scripting

Not exposed to Lua nor Python.
