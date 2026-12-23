#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <fuzz_helper.hpp>
#include <string>
#include <variant>
#include <vector>

#include <sihd/net/utils.hpp>
#include <sihd/util/ArrayView.hpp>

#include "../src/linux/ip_packet.hpp"
#include <fuzzer/FuzzedDataProvider.h>

using namespace sihd::net::linux_::ip_packet;
using namespace sihd::util;

namespace
{
constexpr uint8_t protocol_tcp = 6;
constexpr uint8_t protocol_udp = 17;

bool is_inside(ArrUByteView packet, ArrUByteView payload)
{
    return payload.size() == 0
           || (payload.data() >= packet.data() && payload.data() + payload.size() <= packet.data() + packet.size());
}

// ones' complement sum over the pseudo header and the segment: 0 for a valid checksum
uint16_t verify_checksum(const std::vector<uint8_t> & packet, const FlowKey & key)
{
    const size_t ip_size = key.version == 4 ? 20 : 40;
    const size_t address_size = key.version == 4 ? 4 : 16;
    const size_t size = packet.size() - ip_size;
    uint32_t sum = sihd::net::utils::checksum_add(ArrUByteView(key.src.data(), address_size));
    sum = sihd::net::utils::checksum_add(ArrUByteView(key.dst.data(), address_size), sum);
    sum += key.protocol;
    sum += static_cast<uint32_t>(size >> 16) + static_cast<uint32_t>(size & 0xffff);
    return sihd::net::utils::checksum(ArrUByteView(packet.data() + ip_size, size), sum);
}

void check_swapped(const FlowKey & reply, const FlowKey & key)
{
    test::fuzz_check(reply.version == key.version && reply.protocol == key.protocol, "a reply keeps the protocol");
    test::fuzz_check(reply.src == key.dst && reply.dst == key.src, "a reply swaps the addresses");
    test::fuzz_check(reply.src_port == key.dst_port && reply.dst_port == key.src_port, "a reply swaps the ports");
}

bool same_bytes(ArrUByteView left, ArrUByteView right)
{
    return left.size() == right.size() && std::equal(left.data(), left.data() + left.size(), right.data());
}

void check_packet(ArrUByteView data)
{
    const auto parsed = parse(data);
    if (!parsed)
        return;

    const bool udp = std::holds_alternative<UdpDatagram>(*parsed);
    const FlowKey & key = udp ? std::get<UdpDatagram>(*parsed).key : std::get<TcpPacket>(*parsed).key;
    const ArrUByteView payload = udp ? std::get<UdpDatagram>(*parsed).payload
                                     : std::get<TcpPacket>(*parsed).segment.payload;

    test::fuzz_check(key.version == (data.data()[0] >> 4) && (key.version == 4 || key.version == 6),
                     "the version is the one of the header");
    test::fuzz_check(key.protocol == (udp ? protocol_udp : protocol_tcp), "the protocol tells the kind of packet");
    test::fuzz_check(is_inside(data, payload), "the payload stays inside the packet");
    test::fuzz_check(payload.size() + (udp ? 8u : 20u) + (key.version == 4 ? 20u : 40u) <= data.size(),
                     "the headers and the payload fit the packet");
    if (key.version == 4)
    {
        test::fuzz_check(std::all_of(key.src.begin() + 4, key.src.end(), std::logical_not<>())
                             && std::all_of(key.dst.begin() + 4, key.dst.end(), std::logical_not<>()),
                         "an ipv4 address uses its first four bytes");
    }
    (void)destination(key);

    std::vector<uint8_t> out;
    if (udp)
        build_udp_reply(out, key, payload);
    else
    {
        TcpSegment segment = std::get<TcpPacket>(*parsed).segment;
        build_tcp_reply(out, key, segment);
    }
    // a reply longer than the length field of its header is not a packet
    const size_t length = out.size() - (key.version == 4 ? 0 : 40);
    if (length > 0xffff)
        return;

    const auto replied = parse(ArrUByteView(out.data(), out.size()));
    test::fuzz_check(replied.has_value(), "a built reply parses");
    test::fuzz_check(std::holds_alternative<UdpDatagram>(*replied) == udp, "a reply keeps its kind");
    test::fuzz_check(verify_checksum(out, key) == 0, "a reply has a valid transport checksum");
    if (key.version == 4)
        test::fuzz_check(sihd::net::utils::checksum(ArrUByteView(out.data(), 20)) == 0,
                         "a reply has a valid header checksum");
    if (udp)
    {
        const UdpDatagram & reply = std::get<UdpDatagram>(*replied);
        check_swapped(reply.key, key);
        test::fuzz_check(same_bytes(reply.payload, payload), "a udp reply keeps its payload");
        return;
    }
    const TcpPacket & reply = std::get<TcpPacket>(*replied);
    const TcpSegment & sent = std::get<TcpPacket>(*parsed).segment;
    check_swapped(reply.key, key);
    test::fuzz_check(reply.segment.seq == sent.seq && reply.segment.ack == sent.ack && reply.segment.flags == sent.flags
                         && reply.segment.window == sent.window && reply.segment.mss == sent.mss,
                     "a tcp reply keeps its header");
    test::fuzz_check(same_bytes(reply.segment.payload, payload), "a tcp reply keeps its payload");
}

// a well formed ip header in front of the fuzz bytes, with lengths that may lie
std::vector<uint8_t> make_packet(FuzzedDataProvider & provider)
{
    const bool ipv4 = provider.ConsumeBool();
    const uint8_t protocol = provider.ConsumeBool() ? protocol_tcp : protocol_udp;
    const int lie = provider.ConsumeIntegralInRange<int>(-4, 4);
    const std::vector<uint8_t> segment = provider.ConsumeRemainingBytes<uint8_t>();

    std::vector<uint8_t> packet(ipv4 ? 20 : 40, 1);
    const size_t length = static_cast<size_t>(static_cast<int>(segment.size() + (ipv4 ? 20 : 0)) + lie);
    if (ipv4)
    {
        packet[0] = 0x45;
        packet[2] = static_cast<uint8_t>(length >> 8);
        packet[3] = static_cast<uint8_t>(length);
        packet[6] = 0;
        packet[7] = 0;
        packet[9] = protocol;
    }
    else
    {
        packet[0] = 0x60;
        packet[4] = static_cast<uint8_t>(length >> 8);
        packet[5] = static_cast<uint8_t>(length);
        packet[6] = protocol;
    }
    packet.insert(packet.end(), segment.begin(), segment.end());
    return packet;
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    FuzzedDataProvider provider(data, size);
    // copies: a read past the end is one asan reports
    std::vector<uint8_t> packet;
    if (provider.ConsumeBool())
        packet = make_packet(provider);
    else
        packet = provider.ConsumeRemainingBytes<uint8_t>();
    packet.shrink_to_fit();
    check_packet(ArrUByteView(packet.data(), packet.size()));
    return 0;
}
