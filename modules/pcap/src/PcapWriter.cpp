#include <pcap.h>

#include <sihd/pcap/PcapWriter.hpp>
#include <sihd/pcap/utils.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/NamedFactory.hpp>
#include <sihd/util/Result.hpp>

using namespace sihd::util;

namespace sihd::pcap
{

struct PcapWriter::Impl
{
        pcap_t *pcap_ptr {nullptr};
        pcap_dumper_t *dumper_ptr {nullptr};
};

SIHD_REGISTER_FACTORY(PcapWriter)

SIHD_LOGGER;

PcapWriter::PcapWriter(const std::string & name, Node *parent):
    Named(name, parent),
    _impl_ptr(std::make_unique<Impl>()),
    _clock_ptr(&_default_clock),
    _linktype(0),
    _snaplen(65535)
{
    utils::init();
    this->add_conf("datalink", &PcapWriter::set_datalink);
    this->add_conf("snaplen", &PcapWriter::set_snaplen);
}

PcapWriter::~PcapWriter()
{
    if (!this->close())
        SIHD_LOG(error, "PcapWriter: the capture file is incomplete, a write failed");
}

std::string PcapWriter::error()
{
    if (_impl_ptr->pcap_ptr == nullptr)
        return {};
    return pcap_geterr(_impl_ptr->pcap_ptr);
}

bool PcapWriter::set_datalink(int dtl)
{
    if (utils::is_datalink(dtl) == false)
    {
        SIHD_LOG(error, "PcapWriter: is not a datalink: {}", dtl);
        return false;
    }
    _linktype = dtl;
    return true;
}

bool PcapWriter::set_snaplen(int len)
{
    _snaplen = len;
    return true;
}

Result<void> PcapWriter::open(ZStringView path, int datalink, int snaplen)
{
    if (this->set_datalink(datalink) == false || this->set_snaplen(snaplen) == false)
        return std::unexpected(Error(ErrorCode::invalid_argument, "cannot set datalink or snaplen"));
    return this->open(path);
}

Result<void> PcapWriter::open(ZStringView path, int datalink)
{
    if (this->set_datalink(datalink) == false)
        return std::unexpected(Error(ErrorCode::invalid_argument, "cannot set datalink"));
    return this->open(path);
}

Result<void> PcapWriter::open(ZStringView path)
{
    if (!this->close())
        SIHD_LOG(error, "PcapWriter: the previous capture file is incomplete, a write failed");
    _impl_ptr->pcap_ptr = pcap_open_dead(_linktype, _snaplen);
    if (_impl_ptr->pcap_ptr == nullptr)
        return std::unexpected(Error(ErrorCode::io_error, "can not open fake pcap for writing"));
    if ((_impl_ptr->dumper_ptr = pcap_dump_open(_impl_ptr->pcap_ptr, path.c_str())) == nullptr)
    {
        auto error = Error(ErrorCode::io_error,
                           "can not open pcap for writing '{}': {}",
                           path,
                           pcap_geterr(_impl_ptr->pcap_ptr));
        this->close();
        return std::unexpected(std::move(error));
    }
    return {};
}

bool PcapWriter::is_open() const
{
    return _impl_ptr->pcap_ptr != nullptr;
}

bool PcapWriter::close()
{
    bool written = true;
    if (_impl_ptr->dumper_ptr != nullptr)
    {
        // pcap_dump_close reports nothing
        written = pcap_dump_flush(_impl_ptr->dumper_ptr) == 0 && ferror(pcap_dump_file(_impl_ptr->dumper_ptr)) == 0;
        pcap_dump_close(_impl_ptr->dumper_ptr);
        _impl_ptr->dumper_ptr = nullptr;
    }
    if (_impl_ptr->pcap_ptr != nullptr)
    {
        pcap_close(_impl_ptr->pcap_ptr);
        _impl_ptr->pcap_ptr = nullptr;
    }
    return written;
}

FILE *PcapWriter::file()
{
    if (_impl_ptr->dumper_ptr == nullptr)
        return nullptr;
    return pcap_dump_file(_impl_ptr->dumper_ptr);
}

ssize_t PcapWriter::write(ArrCharView view, Timestamp timestamp)
{
    if (_impl_ptr->dumper_ptr == nullptr)
        return -1;
    pcap_pkthdr hdr;
    hdr.caplen = view.size();
    hdr.len = view.size();
    hdr.ts = time::to_tv(time::to_micro(timestamp.get()));
    pcap_dump((u_char *)_impl_ptr->dumper_ptr, &hdr, (const u_char *)view.data());
    if (ferror(pcap_dump_file(_impl_ptr->dumper_ptr)) != 0)
        return -1;
    return view.size();
}

ssize_t PcapWriter::write(ArrCharView view)
{
    return write(view, _clock_ptr->now());
}

ssize_t PcapWriter::write(ArrCharView view, time::UnixTime sec, time::UnixTime usec)
{
    if (_impl_ptr->dumper_ptr == nullptr)
        return -1;
    pcap_pkthdr hdr;
    hdr.caplen = view.size();
    hdr.len = view.size();
    hdr.ts.tv_sec = sec;
    hdr.ts.tv_usec = usec;
    pcap_dump((u_char *)_impl_ptr->dumper_ptr, &hdr, (const u_char *)view.data());
    if (ferror(pcap_dump_file(_impl_ptr->dumper_ptr)) != 0)
        return -1;
    return view.size();
}

int64_t PcapWriter::pos()
{
    if (_impl_ptr->dumper_ptr == nullptr)
        return -1;
    return pcap_dump_ftell64(_impl_ptr->dumper_ptr);
}

bool PcapWriter::flush()
{
    if (_impl_ptr->dumper_ptr == nullptr)
        return false;
    return pcap_dump_flush(_impl_ptr->dumper_ptr) == 0;
}

int PcapWriter::snaplen()
{
    return pcap_snapshot(_impl_ptr->pcap_ptr);
}

int PcapWriter::datalink()
{
    return pcap_datalink(_impl_ptr->pcap_ptr);
}

} // namespace sihd::pcap
