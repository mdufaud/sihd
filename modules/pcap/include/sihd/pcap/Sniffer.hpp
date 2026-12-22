#ifndef __SIHD_PCAP_SNIFFER_HPP__
#define __SIHD_PCAP_SNIFFER_HPP__

#include <cstdint>
#include <memory>
#include <optional>

#include <sihd/util/ABlockingService.hpp>
#include <sihd/util/Array.hpp>
#include <sihd/util/Configurable.hpp>
#include <sihd/util/IReader.hpp>
#include <sihd/util/Node.hpp>
#include <sihd/util/Observable.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/ZStringView.hpp>

namespace sihd::pcap
{

class Sniffer: public sihd::util::Named,
               public sihd::util::Configurable,
               public sihd::util::IReaderTimestamp,
               public sihd::util::ABlockingService,
               public sihd::util::Observable<Sniffer>
{
    public:
        struct Stats
        {
                uint32_t received;
                uint32_t dropped;
                uint32_t if_dropped;
        };

        Sniffer(const std::string & name, sihd::util::Node *parent = nullptr);
        ~Sniffer();

        sihd::util::Result<void> open(sihd::util::ZStringView source);
        bool close();
        bool is_open() const;

        sihd::util::Result<void> activate();
        bool is_active() const;

        bool sniff();
        // sniff one packet: false means no packet, an error means the read failed
        sihd::util::Result<bool> read_next() override;
        // any thread: a blocked read_next or sniff returns without a packet, libpcap's timeout does not on linux
        void interrupt();
        sihd::util::Result<size_t> inject(sihd::util::ArrCharView frame);
        bool get_read_data(sihd::util::ArrCharView & view) const override;
        sihd::util::Result<sihd::util::Timestamp> get_read_timestamp() const override;
        const sihd::util::ArrByte & data() const;
        // length on the wire of the last packet, larger than its data when the snaplen cut it
        size_t packet_len() const;

        bool set_max_sniff(size_t n);
        bool set_linux_protocol(int protocol);
        bool set_promiscuous(bool active);
        bool set_monitor(bool active);
        bool set_immediate(bool active);
        bool set_timestamp_nano(bool active);
        bool set_nonblock(bool block);
        bool set_datalink(int datalink);
        bool set_timestamp_type(int ts_type);
        bool set_buffer_size(int size);
        bool set_snaplen(int len);
        bool set_timeout(int ms);
        // in / out / both
        bool set_direction(std::string_view direction);

        bool set_filter(sihd::util::ZStringView filter);

        std::vector<int> datalinks();
        std::vector<int> timestamp_types();

        bool can_monitor();
        bool is_nonblock();
        bool timestamp_nano();
        bool timestamp_micro();
        int timestamp_type();
        int snaplen();
        int datalink();

        sihd::util::Result<int> pollable_fd();
        std::optional<Stats> stats();

        std::string error();

        const sihd::util::ArrByte & array() const;

    protected:
        bool on_start() override;
        bool on_stop() override;

    private:
        struct Impl;
        std::unique_ptr<Impl> _impl_ptr;

        void _new_packet(const void *hdr, const void *bytes);
        bool _check_open() const;
        void _log_if_error(int ret);

        bool _active;
        int _max_sniff;
        int _timestamp_type;
        bool _nano_precision;

        sihd::util::Timestamp _pkt_nano_timestamp;
        size_t _packet_len;
        sihd::util::ArrByte _array;
};

} // namespace sihd::pcap

#endif