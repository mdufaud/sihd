#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include <fmt/format.h>

#include <sihd/mqtt/MqttClient.hpp>
#include <sihd/sys/App.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/Stopwatch.hpp>
#include <sihd/util/time.hpp>

using namespace sihd::util;
using namespace sihd::mqtt;

SIHD_NEW_LOGGER("mqtt-demo");

namespace
{

constexpr Duration loop_slice(time::milli(100));
constexpr Duration disconnect_bound(time::sec(1));

struct Arguments
{
        std::string host = "localhost";
        int port = 1883;
        std::string user;
        std::string password;
        std::string cafile;
        std::string subscribe;
        std::string publish;
        std::string message;
};

class DemoHandler: public AMqttHandler
{
    public:
        DemoHandler(const Arguments & args): _args(args) {}

        void set_client(MqttClient & client) { _client = &client; }

        bool done() const { return _done; }
        bool failed() const { return _failed; }

        void on_connect() override
        {
            SIHD_LOG(notice, "connected to {}:{}", _args.host, _args.port);
            if (!_args.subscribe.empty())
            {
                auto subscribed = _client->subscribe(_args.subscribe);
                if (SIHD_UNEXPECTED_LOG(subscribed))
                    this->fail();
                return;
            }
            auto published = _client->publish(_args.publish, std::string_view(_args.message));
            if (SIHD_UNEXPECTED_LOG(published))
                _failed = true;
            auto disconnected = _client->disconnect();
            SIHD_UNEXPECTED_LOG(disconnected);
            _done = true;
        }

        void on_message(const Message & message) override
        {
            fmt::print("{} {}\n", message.topic, message.payload.cpp_str_view());
            std::fflush(stdout);
        }

        void on_subscribe(std::string_view filter, const Result<void> & result) override
        {
            if (SIHD_UNEXPECTED_LOG(result))
                this->fail();
            else
                SIHD_LOG(notice, "subscribed to '{}', press ctrl+C to stop", filter);
        }

    private:
        void fail()
        {
            _failed = true;
            _done = true;
        }

        const Arguments & _args;
        MqttClient *_client = nullptr;
        bool _done = false;
        bool _failed = false;
};

bool configure(MqttClient & client, const Arguments & args)
{
    if (!args.user.empty() && !client.set_credentials(args.user, args.password))
        return false;
    if (args.cafile.empty())
        return true;
    sihd::crypto::TlsContext context;
    auto loaded = context.init(false).and_then([&] { return context.load_ca_cert(args.cafile); });
    if (SIHD_UNEXPECTED_LOG(loaded))
        return false;
    return client.set_tls_context(context);
}

int run_client(sihd::sys::App & app, const Arguments & args)
{
    DemoHandler handler(args);
    MqttClient client("", handler);
    handler.set_client(client);
    if (!configure(client, args))
    {
        SIHD_LOG(error, "cannot configure the client");
        return EXIT_FAILURE;
    }

    auto connected = client.connect(args.host, args.port);
    if (SIHD_UNEXPECTED_LOG(connected))
        return EXIT_FAILURE;

    bool lost = false;
    app.loop(Duration(0), [&] {
        auto looped = client.loop(loop_slice);
        if (looped)
            return true;
        lost = !handler.done();
        if (lost)
            SIHD_UNEXPECTED_LOG(looped);
        return false;
    });

    if (client.disconnect())
    {
        const Stopwatch watch;
        while (watch.time() < disconnect_bound && client.loop(loop_slice))
        {
        }
    }

    return lost || handler.failed() ? EXIT_FAILURE : EXIT_SUCCESS;
}

} // namespace

int main(int argc, char **argv)
{
    sihd::sys::App app({
        .name = "mqtt_demo",
        .description = "Print the messages of an MQTT filter (--subscribe) or publish one message (--publish)",
    });

    Arguments args;
    app.root().bind("host", args.host, "broker host");
    app.root().bind("port", args.port, "broker port");
    app.root().bind("user", args.user, "user name");
    app.root().bind("password", args.password, "password of the user");
    app.root().bind("cafile", args.cafile, "CA certificate file, connects with TLS");
    app.root().bind("subscribe", args.subscribe, "topic filter to subscribe to");
    app.root().bind("publish", args.publish, "topic to publish to");
    app.root().bind("message", args.message, "payload of the published message");

    app.root().on_run([&] {
        if (args.subscribe.empty() == args.publish.empty())
        {
            fmt::print(stderr, "exactly one of --subscribe or --publish is required\n{}", app.root().help());
            app.exit(EXIT_FAILURE);
        }
        app.exit(run_client(app, args));
    });

    return app.run(argc, argv);
}
