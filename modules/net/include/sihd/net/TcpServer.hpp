#ifndef __SIHD_NET_TCPSERVER_HPP__
#define __SIHD_NET_TCPSERVER_HPP__

#include <sihd/net/INetServer.hpp>
#include <sihd/net/INetServerHandler.hpp>
#include <sihd/net/Socket.hpp>
#include <sihd/sys/EventPoll.hpp>
#include <sihd/util/ABlockingService.hpp>
#include <sihd/util/Clocks.hpp>
#include <sihd/util/Configurable.hpp>
#include <sihd/util/IHandler.hpp>
#include <sihd/util/Named.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/Timestamp.hpp>
#include <sihd/util/Waitable.hpp>

namespace sihd::net
{

class TcpServer: public INetServer,
                 public sihd::util::ABlockingService,
                 public sihd::util::Named,
                 public sihd::util::Configurable,
                 public sihd::util::IHandler<sihd::sys::EventPoll *>
{
    public:
        TcpServer(const std::string & name, sihd::util::Node *parent = nullptr);
        virtual ~TcpServer();

        sihd::util::Result<void> open_socket(bool ipv6 = false);
        sihd::util::Result<void> open_socket_unix();
        bool socket_opened();

        sihd::util::Result<void> bind(const IpAddr & addr);
        sihd::util::Result<void> bind_unix(std::string_view path);

        sihd::util::Result<void> open_and_bind(const IpAddr & ip);
        sihd::util::Result<void> open_and_bind(std::string_view ip, int port);
        sihd::util::Result<void> open_unix_and_bind(std::string_view path);

        sihd::util::Result<void> close();

        sihd::util::Result<int> accept_client(IpAddr *client_ip = nullptr, int timeout_ms = -1) override;
        bool add_client_read(int socket) override;
        bool add_client_write(int socket) override;
        bool remove_client_read(int socket) override;
        bool remove_client_write(int socket) override;

        bool set_queue_size(size_t size);
        bool set_poll_timeout(int milliseconds);
        bool set_poll_limit(int limit);

        void set_server_handler(INetServerHandler *handler);

        // to set blocking/broadcast
        const Socket & socket() const;
        size_t queue_size() const;

        bool is_ready() const override;
        bool wait_ready(sihd::util::Duration timeout) const override;

    protected:
        void handle(sihd::sys::EventPoll *poll) override;
        bool on_start() override;
        bool on_stop() override;

    private:
        void _setup_poll();

        Socket _socket;
        size_t _queue_size;
        std::mutex _poll_mutex;
        sihd::sys::EventPoll _poll;
        INetServerHandler *_server_handler_ptr;
        sihd::util::SteadyClock _clock;
        // when to watch the listener again after a failed accept, 0 while it is watched
        sihd::util::Timestamp _accept_resume {0};
};

} // namespace sihd::net

#endif