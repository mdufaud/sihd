#ifndef __SIHD_MQTT_DEVMQTTCLIENT_HPP__
#define __SIHD_MQTT_DEVMQTTCLIENT_HPP__

#include <atomic>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <sihd/core/Device.hpp>
#include <sihd/mqtt/AMqttHandler.hpp>
#include <sihd/mqtt/MqttClient.hpp>
#include <sihd/util/IRunnable.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/Synchronizer.hpp>
#include <sihd/util/Waitable.hpp>
#include <sihd/util/Worker.hpp>

namespace sihd::mqtt
{

// every link which is not a subscription output is an input, published as raw bytes on <publish_prefix>/<name>
class DevMqttClient: public sihd::core::Device,
                     public AMqttHandler,
                     protected sihd::util::IRunnable
{
    public:
        DevMqttClient(const std::string & name, sihd::util::Node *parent = nullptr);
        virtual ~DevMqttClient();

        bool is_running() const override;

        // setters throw std::logic_error while running
        bool set_host(const std::string & host);
        bool set_port(int port);
        bool set_client_id(const std::string & client_id);
        bool set_username(const std::string & username);
        bool set_password(const std::string & password);
        bool set_ca_file(const std::string & ca_file);
        // "3.1.1" or "5"
        bool set_protocol(const std::string & protocol);
        // 0: no session, else protocol "5" and a client id are needed to start
        bool set_session_expiry(int milliseconds);
        bool set_keepalive(int milliseconds);
        bool set_qos(int qos);
        bool set_publish_prefix(const std::string & prefix);
        bool set_buffer_capacity(size_t capacity);
        bool set_connect_timeout(int milliseconds);
        bool set_reconnect_interval(int milliseconds);

        // declares the output channel 'name', throws std::logic_error once init has been done
        bool add_subscription(const std::string & name, const std::string & topic_filter);

        void on_connect() override;
        void on_message(const Message & message) override;
        void on_disconnect() override;
        void on_subscribe(std::string_view filter, const sihd::util::Result<void> & result) override;

    protected:
        using sihd::core::Device::handle;

        void handle(sihd::core::Channel *c) override;

        bool on_init() override;
        bool on_start() override;
        bool on_stop() override;
        bool on_reset() override;

        bool run() override;

    private:
        struct Subscription
        {
                std::string name;
                std::string filter;
                sihd::core::Channel *channel = nullptr;
        };

        struct Publication
        {
                std::string name;
                std::string topic;
        };

        void _refuse_while_running(std::string_view what) const;
        bool _bind_channels();
        bool _create_client();
        bool _configure_tls();
        sihd::util::Result<void> _connect();
        void _reconnect();
        void _disconnect();
        void _set_connected(bool connected);

        std::optional<MqttClient> _client;
        sihd::util::Worker _worker;
        sihd::util::Synchronizer _start_sync;
        sihd::util::Waitable _waitable;
        std::atomic<bool> _stop_requested;
        bool _start_ok;

        // worker thread only: state of the running connection attempt
        bool _accepted;
        bool _refused;
        size_t _unanswered;

        std::string _host;
        int _port;
        std::string _client_id;
        std::string _username;
        std::string _password;
        std::string _ca_file;
        Protocol _protocol;
        int _session_expiry;
        int _keepalive;
        int _qos;
        std::string _publish_prefix;
        size_t _buffer_capacity;
        int _connect_timeout;
        int _reconnect_interval;

        std::vector<Subscription> _subscriptions;
        std::multimap<sihd::core::Channel *, Publication> _inputs;
        sihd::core::Channel *_channel_connected;
};

} // namespace sihd::mqtt

#endif
