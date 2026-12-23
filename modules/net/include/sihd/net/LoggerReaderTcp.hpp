#ifndef __SIHD_NET_LOGGERREADERTCP_HPP__
#define __SIHD_NET_LOGGERREADERTCP_HPP__

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>

#include <sihd/net/BasicServerHandler.hpp>
#include <sihd/net/LoggerEndpoint.hpp>
#include <sihd/net/TcpServer.hpp>
#include <sihd/util/ABlockingService.hpp>
#include <sihd/util/Clocks.hpp>
#include <sihd/util/Configurable.hpp>
#include <sihd/util/Duration.hpp>
#include <sihd/util/IHandler.hpp>
#include <sihd/util/Named.hpp>
#include <sihd/util/Result.hpp>

namespace sihd::net
{

class LoggerReaderTcp: public sihd::util::Named,
                       public sihd::util::Configurable,
                       public sihd::util::ABlockingService,
                       public sihd::util::IHandler<BasicServerHandler *>
{
    public:
        static constexpr size_t max_record_size = 16 * 1024 * 1024;
        static constexpr size_t default_max_pending_size = 64 * 1024 * 1024;
        static constexpr int default_record_timeout_ms = 30 * 1000;

        LoggerReaderTcp(const std::string & name, sihd::util::Node *parent = nullptr);
        virtual ~LoggerReaderTcp();

        bool set_host(std::string_view host);
        bool set_port(int port);
        bool set_unix_path(std::string_view path);
        // bytes of unfinished records over all clients, 0 for no bound
        bool set_max_pending_size(size_t size);
        // time a client has to finish a record, 0 for no bound
        bool set_record_timeout(int milliseconds);

        sihd::util::Result<int> local_port() const;

        bool is_ready() const override;
        bool wait_ready(sihd::util::Duration timeout) const override;

    protected:
        void handle(BasicServerHandler *handler) override;
        bool on_start() override;
        bool on_stop() override;

    private:
        bool _read_records(const BasicServerHandler::ClientPtr & client);
        void _close_clients();
        size_t _pending_size() const;

        TcpServer _server;
        BasicServerHandler _handler;
        std::map<uint64_t, std::string> _pending;
        LoggerEndpoint _endpoint;
        sihd::util::SteadyClock _clock;
        size_t _max_pending_size;
        sihd::util::Duration _record_timeout;
};

} // namespace sihd::net

#endif
