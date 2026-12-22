#include <limits>

#include <sihd/net/TcpServer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/build.hpp>

namespace sihd::net
{

using namespace std::placeholders;
using namespace sihd::util;

SIHD_REGISTER_FACTORY(TcpServer)

SIHD_LOGGER;

namespace
{

constexpr Duration accept_backoff(time::milli(100));

} // namespace

TcpServer::TcpServer(const std::string & name, Node *parent): Named(name, parent)
{
    _server_handler_ptr = nullptr;
    _poll.set_service_wait_stop(true);
    _poll.add_observer(this);

    this->set_queue_size(50);
    this->set_poll_timeout(10);
    this->set_poll_limit(-1);

    this->add_conf("queue_size", &TcpServer::set_queue_size);
    this->add_conf("poll_timeout", &TcpServer::set_poll_timeout);
    this->add_conf("poll_limit", &TcpServer::set_poll_limit);
}

TcpServer::~TcpServer()
{
    if (this->is_running())
        this->stop();
}

bool TcpServer::set_queue_size(size_t size)
{
    // listen(2) takes a 16 bits backlog
    if (size > std::numeric_limits<uint16_t>::max())
    {
        SIHD_LOG(error, "TcpServer: queue size too big: {}", size);
        return false;
    }
    _queue_size = size;
    return true;
}

bool TcpServer::set_poll_limit(int limit)
{
    return _poll.set_limit(limit);
}

bool TcpServer::set_poll_timeout(int milliseconds)
{
    return _poll.set_timeout(milliseconds);
}

Result<void> TcpServer::open_socket_unix()
{
    if (_socket.is_open())
        return std::unexpected(Error(ErrorCode::already_exists, "socket already open"));
    return _socket.open(AF_UNIX, SOCK_STREAM, 0);
}

Result<void> TcpServer::open_socket(bool ipv6)
{
    if (_socket.is_open())
        return std::unexpected(Error(ErrorCode::already_exists, "socket already open"));
    auto res = _socket.open(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (res)
    {
        // SO_REUSEADDR lets another process bind the same port and steal connections on windows
        if constexpr (build::is_windows)
            SIHD_UNEXPECTED_LOG(_socket.set_exclusiveaddruse(true));
        else
            SIHD_UNEXPECTED_LOG(_socket.set_reuseaddr(true));
    }
    return res;
}

bool TcpServer::socket_opened()
{
    return _socket.is_open();
}

Result<void> TcpServer::bind(const IpAddr & addr)
{
    return _socket.bind(addr);
}

Result<void> TcpServer::bind_unix(std::string_view path)
{
    return _socket.bind_unix(path);
}

Result<void> TcpServer::open_and_bind(const IpAddr & ip)
{
    auto opened = this->open_socket(ip.is_ipv6());
    if (!opened)
        return opened;
    auto bound = this->bind(ip);
    // a refused address leaves no unbound socket behind
    if (!bound)
        (void)this->close();
    return bound;
}

Result<void> TcpServer::open_and_bind(std::string_view ip, int port)
{
    return this->open_and_bind(IpAddr(ip, port));
}

Result<void> TcpServer::open_unix_and_bind(std::string_view path)
{
    auto opened = this->open_socket_unix();
    if (!opened)
        return opened;
    auto bound = this->bind_unix(path);
    if (!bound)
        (void)this->close();
    return bound;
}

Result<void> TcpServer::close()
{
    (void)_socket.shutdown();
    return _socket.close();
}

void TcpServer::set_server_handler(INetServerHandler *handler)
{
    _server_handler_ptr = handler;
}

const Socket & TcpServer::socket() const
{
    return _socket;
}

size_t TcpServer::queue_size() const
{
    return _queue_size;
}

void TcpServer::_setup_poll()
{
    _poll.clear_fds();
    _poll.set_read_fd(_socket.socket());
    _accept_resume = Timestamp(0);
}

Result<int> TcpServer::accept_client(IpAddr *client_ip, int timeout_ms)
{
    Result<int> accepted = client_ip != nullptr ? _socket.accept(*client_ip, timeout_ms) : _socket.accept(timeout_ms);
    // a refused accept (no descriptor left) leaves the listener readable: polling it again would spin
    if (!accepted && _poll.rm_read_fd(_socket.socket()))
        _accept_resume = _clock.now() + accept_backoff;
    return accepted;
}

bool TcpServer::add_client_read(int socket)
{
    return _poll.set_read_fd(socket);
}

bool TcpServer::add_client_write(int socket)
{
    return _poll.set_write_fd(socket);
}

bool TcpServer::remove_client_read(int socket)
{
    return _poll.rm_read_fd(socket);
}

bool TcpServer::remove_client_write(int socket)
{
    return _poll.rm_write_fd(socket);
}

bool TcpServer::on_start()
{
    if (_poll.is_running())
        return true;

    this->_setup_poll();
    if (_server_handler_ptr == nullptr)
    {
        SIHD_LOG(error, "TcpServer: cannot serve without a server handler");
        return false;
    }
    if (SIHD_UNEXPECTED_LOG(_socket.listen(this->queue_size())))
        return false;
    return _poll.start();
}

// ready once the poll runs: a stop before would find it stopped and be lost
bool TcpServer::is_ready() const
{
    return _poll.is_ready();
}

bool TcpServer::wait_ready(Duration timeout) const
{
    return _poll.wait_ready(timeout);
}

bool TcpServer::on_stop()
{
    _poll.stop();
    _poll.clear_fds();
    return true;
}

void TcpServer::handle(sihd::sys::EventPoll *poll)
{
    if (this->service_relay_stop(poll))
        return;
    if (poll->polling_timeout())
        _server_handler_ptr->handle_no_activity(this, poll->polling_time());
    else
        _server_handler_ptr->handle_activity(this, poll->polling_time());

    if (_accept_resume.get() > 0 && _clock.now() >= _accept_resume && poll->set_read_fd(_socket.socket()))
        _accept_resume = Timestamp(0);

    auto events = poll->events();
    for (const auto & event : events)
    {
        if (event.fd == _socket.socket())
        {
            if (event.readable)
                _server_handler_ptr->handle_new_client(this);
            else if (event.closed || event.error)
            {
                // stopping the service from inside its own poll thread would
                // self-deadlock on the wait-stop mutex: flag the loop instead
                poll->request_stop();
                break;
            }
        }
        else
        {
            // wine's WSAPoll reports a FIN as POLLHUP without POLLIN: the read must still run
            if (event.readable || event.closed || event.error)
                _server_handler_ptr->handle_client_read(this, event.fd);

            // writable is served even when readable: a POLLIN flood would starve a pending write
            if (event.writable)
                _server_handler_ptr->handle_client_write(this, event.fd);
        }
    }
    _server_handler_ptr->handle_after_activity(this);
}

} // namespace sihd::net