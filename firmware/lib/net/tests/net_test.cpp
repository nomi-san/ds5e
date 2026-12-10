// Tests for the board's sans-IO IPv4 stack. MIT License.
//
// Frames are built and taken apart here byte by byte, with a checksum written apart from the
// stack's (one byte at a time), so the stack's encoder is never checked against itself.
#include <ds5e/net.hpp>

#include <cstring>
#include <memory>
#include <vector>

#include "test.hpp"

using namespace ds5e;
using namespace ds5e::net;

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint8_t  kBoardMac[6] = {0x04, 0xE9, 0xE5, 0x00, 0x00, 0x01};
constexpr uint8_t  kHostMac[6] = {0x30, 0x56, 0x0F, 0x00, 0x00, 0x02};
constexpr uint8_t  kOtherMac[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x03};
constexpr uint8_t  kRouterMac[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x04};
constexpr uint8_t  kAllMac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr uint8_t  kNoMac[6] = {};
constexpr uint32_t kBoardIp = 0xC0A80132;   // 192.168.1.50
constexpr uint32_t kHostIp = 0xC0A801C0;    // 192.168.1.192
constexpr uint32_t kOtherIp = 0xC0A80140;   // 192.168.1.64
constexpr uint32_t kRouterIp = 0xC0A80101;  // 192.168.1.1
constexpr uint32_t kFarIp = 0x08080808;     // off the subnet
constexpr uint32_t kSubnetBroadcast = 0xC0A801FF;
constexpr uint16_t kIpv4 = 0x0800;
constexpr uint16_t kArp = 0x0806;

// CHECK and CHECK_EQ that end the test on failure; each operand is evaluated once.
#define REQUIRE(expression)                                                           \
    do {                                                                              \
        const bool require_ok_ = static_cast<bool>(expression);                       \
        if (!require_ok_) {                                                           \
            ::test::fail(__FILE__, __LINE__, #expression);                            \
            return;                                                                   \
        }                                                                             \
    } while (0)

#define REQUIRE_EQ(a, b)                                                              \
    do {                                                                              \
        const auto require_a_ = (a);                                                  \
        const auto require_b_ = (b);                                                  \
        if (!(require_a_ == require_b_)) {                                            \
            ::test::fail_eq(__FILE__, __LINE__, #a, #b, ::test::number(require_a_),   \
                            ::test::number(require_b_));                              \
            return;                                                                   \
        }                                                                             \
    } while (0)

void put16(Bytes& b, uint16_t v)
{
    b.push_back(static_cast<uint8_t>(v >> 8));
    b.push_back(static_cast<uint8_t>(v));
}

void put32(Bytes& b, uint32_t v)
{
    put16(b, static_cast<uint16_t>(v >> 16));
    put16(b, static_cast<uint16_t>(v));
}

void put_mac(Bytes& b, const uint8_t* mac) { b.insert(b.end(), mac, mac + 6); }

uint16_t get16(const Bytes& b, size_t at) { return static_cast<uint16_t>(b[at] << 8 | b[at + 1]); }

uint32_t get32(const Bytes& b, size_t at)
{
    return static_cast<uint32_t>(get16(b, at)) << 16 | get16(b, at + 2);
}

// RFC 1071, one byte at a time: even offsets are high halves.
uint16_t ref_checksum(const uint8_t* p, size_t n)
{
    uint32_t sum = 0;
    for (size_t i = 0; i < n; ++i) sum += (i % 2 == 0) ? static_cast<uint32_t>(p[i]) << 8 : p[i];
    while (sum > 0xFFFF) sum = (sum & 0xFFFF) + (sum >> 16);
    return static_cast<uint16_t>(~sum & 0xFFFF);
}

uint16_t ref_udp_checksum(uint32_t source, uint32_t destination, const uint8_t* udp, size_t length)
{
    Bytes p;
    put32(p, source);
    put32(p, destination);
    p.push_back(0);
    p.push_back(17);
    put16(p, static_cast<uint16_t>(length));
    p.insert(p.end(), udp, udp + length);
    return ref_checksum(p.data(), p.size());
}

Bytes eth(const uint8_t* destination, const uint8_t* source, uint16_t type, const Bytes& payload)
{
    Bytes f;
    put_mac(f, destination);
    put_mac(f, source);
    put16(f, type);
    f.insert(f.end(), payload.begin(), payload.end());
    return f;
}

Bytes arp(uint16_t op, const uint8_t* sender_mac, uint32_t sender_ip, const uint8_t* target_mac, uint32_t target_ip)
{
    Bytes a;
    put16(a, 1);
    put16(a, kIpv4);
    a.push_back(6);
    a.push_back(4);
    put16(a, op);
    put_mac(a, sender_mac);
    put32(a, sender_ip);
    put_mac(a, target_mac);
    put32(a, target_ip);
    return a;
}

Bytes padded(Bytes frame)
{
    if (frame.size() < 60) frame.resize(60, 0);
    return frame;
}

struct IpOptions {
    uint8_t  words = 5;  // header length in 32-bit words; more adds NOP options
    uint16_t flags = 0x4000;
    bool     bad_checksum = false;
};

Bytes ipv4(uint32_t source, uint32_t destination, uint8_t protocol, const Bytes& payload, IpOptions o = {})
{
    Bytes h;
    h.push_back(static_cast<uint8_t>(0x40 | o.words));
    h.push_back(0);
    put16(h, static_cast<uint16_t>(o.words * 4u + payload.size()));
    put16(h, 0x1234);
    put16(h, o.flags);
    h.push_back(128);
    h.push_back(protocol);
    put16(h, 0);
    put32(h, source);
    put32(h, destination);
    while (h.size() < o.words * 4u) h.push_back(0x01);
    uint16_t sum = ref_checksum(h.data(), h.size());
    if (o.bad_checksum) sum = static_cast<uint16_t>(sum ^ 1);
    h[10] = static_cast<uint8_t>(sum >> 8);
    h[11] = static_cast<uint8_t>(sum);
    h.insert(h.end(), payload.begin(), payload.end());
    return h;
}

Bytes udp(uint32_t source, uint32_t destination, uint16_t from_port, uint16_t to_port, const Bytes& data,
          bool with_checksum = true)
{
    Bytes u;
    put16(u, from_port);
    put16(u, to_port);
    put16(u, static_cast<uint16_t>(8 + data.size()));
    put16(u, 0);
    u.insert(u.end(), data.begin(), data.end());
    if (with_checksum) {
        uint16_t sum = ref_udp_checksum(source, destination, u.data(), u.size());
        if (!sum) sum = 0xFFFF;
        u[6] = static_cast<uint8_t>(sum >> 8);
        u[7] = static_cast<uint8_t>(sum);
    }
    return u;
}

Bytes icmp(uint8_t type, uint16_t id, uint16_t seq, const Bytes& data)
{
    Bytes m;
    m.push_back(type);
    m.push_back(0);
    put16(m, 0);
    put16(m, id);
    put16(m, seq);
    m.insert(m.end(), data.begin(), data.end());
    const uint16_t sum = ref_checksum(m.data(), m.size());
    m[2] = static_cast<uint8_t>(sum >> 8);
    m[3] = static_cast<uint8_t>(sum);
    return m;
}

// An IPv4 packet in a frame from the host to the board.
Bytes from_host(const Bytes& packet, const uint8_t* destination_mac = kBoardMac)
{
    return eth(destination_mac, kHostMac, kIpv4, packet);
}

Bytes ping_from_host(uint16_t seq = 1) { return from_host(ipv4(kHostIp, kBoardIp, 1, icmp(8, 1, seq, Bytes(32, 0x61)))); }

Config board_config(uint32_t gateway = kRouterIp)
{
    Config c;
    std::memcpy(c.mac, kBoardMac, 6);
    c.address = kBoardIp;
    c.netmask = 0xFFFFFF00;
    c.gateway = gateway;
    return c;
}

// A stack with its link up. Stacks hold several frames, so they live on the heap.
std::unique_ptr<Stack> up_stack(uint32_t now_us = 1000, uint32_t gateway = kRouterIp)
{
    auto s = std::make_unique<Stack>(board_config(gateway));
    s->set_link(true, now_us);
    return s;
}

std::vector<Bytes> take(Stack& s)
{
    std::vector<Bytes> out;
    uint8_t buffer[1600];
    while (const size_t n = s.poll_transmit(buffer, sizeof buffer)) out.emplace_back(buffer, buffer + n);
    return out;
}

// A stack whose two announcements went out, at 1 ms and 2.001 s.
std::unique_ptr<Stack> quiet_stack(uint32_t gateway = kRouterIp)
{
    auto s = up_stack(1000, gateway);
    s->handle_timeout(1000 + Stack::kAnnounceIntervalUs);
    take(*s);
    return s;
}

void feed(Stack& s, const Bytes& frame, uint32_t now_us = 3'000'000)
{
    s.handle_frame(frame.data(), frame.size(), now_us);
}

struct UdpOut {
    Bytes    destination_mac;
    uint32_t source = 0;
    uint32_t destination = 0;
    uint16_t from_port = 0;
    uint16_t to_port = 0;
    uint16_t flags = 0;
    uint8_t  ttl = 0;
    bool     ip_checksum_ok = false;
    bool     udp_checksum_ok = false;
    Bytes    data;
};

UdpOut parse_udp(const Bytes& f)
{
    UdpOut r;
    CHECK(f.size() >= 60);
    if (f.size() < 42) return r;
    r.destination_mac.assign(f.begin(), f.begin() + 6);
    CHECK_BYTES(f.data() + 6, kBoardMac, 6);
    CHECK_EQ(get16(f, 12), kIpv4);
    CHECK_EQ(f[14], 0x45);
    CHECK_EQ(f[23], 17);
    const size_t total = get16(f, 16);
    CHECK(14 + total <= f.size());
    r.ip_checksum_ok = ref_checksum(f.data() + 14, 20) == 0;
    r.flags = get16(f, 20);
    r.ttl = f[22];
    r.source = get32(f, 26);
    r.destination = get32(f, 30);
    r.from_port = get16(f, 34);
    r.to_port = get16(f, 36);
    const size_t udp_length = get16(f, 38);
    CHECK_EQ(udp_length, total - 20);
    if (14 + total > f.size() || udp_length != total - 20) return r;
    r.udp_checksum_ok = get16(f, 40) != 0 && ref_udp_checksum(r.source, r.destination, f.data() + 34, udp_length) == 0;
    r.data.assign(f.begin() + 42, f.begin() + static_cast<std::ptrdiff_t>(34 + udp_length));
    return r;
}

}  // namespace

TEST(net_checksum_matches_the_rfc1071_example)
{
    const uint8_t data[] = {0x00, 0x01, 0xF2, 0x03, 0xF4, 0xF5, 0xF6, 0xF7};
    CHECK_EQ(checksum_finish(checksum_add(0, data, sizeof data)), 0x220D);
    CHECK_EQ(checksum_finish(checksum_add(checksum_add(0, data, 4), data + 4, 4)), 0x220D);
    const uint8_t odd[] = {0x01, 0x02, 0x03};  // a last odd byte is a high half: 0x0102 + 0x0300
    CHECK_EQ(checksum_finish(checksum_add(0, odd, sizeof odd)), 0xFBFD);
}

TEST(net_checksum_verifies_a_published_ipv4_header)
{
    const uint8_t header[] = {0x45, 0x00, 0x00, 0x73, 0x00, 0x00, 0x40, 0x00, 0x40, 0x11,
                              0xB8, 0x61, 0xC0, 0xA8, 0x00, 0x01, 0xC0, 0xA8, 0x00, 0xC7};
    CHECK_EQ(checksum_finish(checksum_add(0, header, sizeof header)), 0);
    CHECK_EQ(ref_checksum(header, sizeof header), 0);
}

TEST(net_announces_its_address_twice_when_the_link_comes_up)
{
    auto s = std::make_unique<Stack>(board_config());
    uint32_t deadline = 0;
    CHECK(!s->poll_timeout(deadline));
    s->set_link(true, 1000);
    const Bytes announcement = padded(eth(kAllMac, kBoardMac, kArp, arp(1, kBoardMac, kBoardIp, kNoMac, kBoardIp)));
    auto out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK(out[0] == announcement);
    REQUIRE(s->poll_timeout(deadline));
    CHECK_EQ(deadline, 1000u + Stack::kAnnounceIntervalUs);
    s->handle_timeout(deadline - 1);
    CHECK(take(*s).empty());
    s->handle_timeout(deadline);
    out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK(out[0] == announcement);
    CHECK(!s->poll_timeout(deadline));
    CHECK_EQ(s->counters().arp_requests, 2u);
}

TEST(net_answers_arp_requests_for_its_address)
{
    auto s = quiet_stack();
    feed(*s, eth(kAllMac, kHostMac, kArp, arp(1, kHostMac, kHostIp, kNoMac, kBoardIp)));
    const auto out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK(out[0] == padded(eth(kHostMac, kBoardMac, kArp, arp(2, kBoardMac, kBoardIp, kHostMac, kHostIp))));
    CHECK_EQ(s->counters().arp_answered, 1u);
    // The asker is now known: a datagram to it needs no ARP request.
    CHECK(s->send_udp(9555, {kHostIp, 50000}, "x", 1, 3'000'100));
    const auto sent = take(*s);
    REQUIRE_EQ(sent.size(), 1u);
    CHECK_EQ(get16(sent[0], 12), kIpv4);
}

TEST(net_answers_a_probe_for_its_address)
{
    auto s = quiet_stack();
    feed(*s, eth(kAllMac, kOtherMac, kArp, arp(1, kOtherMac, 0, kNoMac, kBoardIp)));
    const auto out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK(out[0] == padded(eth(kOtherMac, kBoardMac, kArp, arp(2, kBoardMac, kBoardIp, kOtherMac, 0))));
}

TEST(net_ignores_arp_for_other_addresses)
{
    auto s = quiet_stack();
    feed(*s, eth(kAllMac, kOtherMac, kArp, arp(1, kOtherMac, kOtherIp, kNoMac, kHostIp)));
    CHECK(take(*s).empty());
    // Nothing was learned about kOtherIp either: sending to it asks first.
    CHECK(s->send_udp(9556, {kOtherIp, 5000}, "x", 1, 3'000'100));
    const auto out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK(out[0] == padded(eth(kAllMac, kBoardMac, kArp, arp(1, kBoardMac, kBoardIp, kNoMac, kOtherIp))));
}

TEST(net_follows_a_neighbor_that_changes_its_mac)
{
    auto s = quiet_stack();
    feed(*s, ping_from_host());
    take(*s);
    // The host's address moves to another MAC, which announces it.
    feed(*s, eth(kAllMac, kOtherMac, kArp, arp(1, kOtherMac, kHostIp, kNoMac, kHostIp)), 3'000'100);
    CHECK(take(*s).empty());
    CHECK(s->send_udp(9555, {kHostIp, 50000}, "x", 1, 3'000'200));
    const auto out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK_BYTES(out[0].data(), kOtherMac, 6);
}

TEST(net_reports_another_host_using_its_address)
{
    auto s = quiet_stack();
    const Bytes theirs = eth(kAllMac, kOtherMac, kArp, arp(1, kOtherMac, kBoardIp, kNoMac, kBoardIp));
    feed(*s, theirs, 5'000'000);
    Event e;
    REQUIRE(s->poll_event(e));
    CHECK(e.kind == EventKind::AddressConflict);
    CHECK_EQ(e.ip, kBoardIp);
    CHECK_BYTES(e.mac, kOtherMac, 6);
    CHECK(take(*s).empty());
    feed(*s, theirs, 5'000'000 + Stack::kConflictHoldoffUs - 1);
    CHECK(!s->poll_event(e));
    feed(*s, theirs, 5'000'000 + Stack::kConflictHoldoffUs);
    CHECK(s->poll_event(e));
    // Our own announcement coming back is no conflict.
    feed(*s, eth(kAllMac, kBoardMac, kArp, arp(1, kBoardMac, kBoardIp, kNoMac, kBoardIp)), 40'000'000);
    CHECK(!s->poll_event(e));
}

TEST(net_answers_pings)
{
    auto s = quiet_stack();
    Bytes data(32);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>('a' + i % 23);
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 1, icmp(8, 0x0001, 0x0042, data))));
    const auto out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    const Bytes& f = out[0];
    REQUIRE_EQ(f.size(), 14u + 20u + 8u + data.size());
    CHECK_BYTES(f.data(), kHostMac, 6);
    CHECK_BYTES(f.data() + 6, kBoardMac, 6);
    CHECK_EQ(get16(f, 12), kIpv4);
    CHECK_EQ(ref_checksum(f.data() + 14, 20), 0);
    CHECK_EQ(f[23], 1);
    CHECK_EQ(get32(f, 26), kBoardIp);
    CHECK_EQ(get32(f, 30), kHostIp);
    CHECK_EQ(get16(f, 16), static_cast<uint16_t>(20 + 8 + data.size()));
    CHECK_EQ(f[34], 0);  // echo reply
    CHECK_EQ(f[35], 0);
    CHECK_EQ(ref_checksum(f.data() + 34, 8 + data.size()), 0);
    CHECK_EQ(get16(f, 38), 0x0001);
    CHECK_EQ(get16(f, 40), 0x0042);
    CHECK_BYTES(f.data() + 42, data.data(), data.size());
    CHECK_EQ(s->counters().icmp_echoes, 1u);
}

TEST(net_ignores_broadcast_pings_and_other_icmp)
{
    auto s = quiet_stack();
    feed(*s, eth(kAllMac, kHostMac, kIpv4, ipv4(kHostIp, kSubnetBroadcast, 1, icmp(8, 1, 1, Bytes(8, 1)))));
    CHECK_EQ(s->counters().not_for_us, 1u);
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 1, icmp(0, 1, 1, Bytes(8, 1)))));  // an echo reply
    CHECK_EQ(s->counters().other_protocol, 1u);
    Bytes bad = icmp(8, 1, 1, Bytes(8, 1));
    bad[9] = static_cast<uint8_t>(bad[9] ^ 0xFF);
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 1, bad)));
    CHECK_EQ(s->counters().bad_checksum, 1u);
    CHECK(take(*s).empty());
}

TEST(net_drops_bad_ipv4)
{
    auto s = quiet_stack();
    const Bytes ping = icmp(8, 1, 1, Bytes(8, 0x55));
    IpOptions bad_checksum;
    bad_checksum.bad_checksum = true;
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 1, ping, bad_checksum)));
    CHECK_EQ(s->counters().bad_checksum, 1u);

    IpOptions more_fragments;
    more_fragments.flags = 0x2000;
    IpOptions later_fragment;
    later_fragment.flags = 0x0001;
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 1, ping, more_fragments)));
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 1, ping, later_fragment)));
    CHECK_EQ(s->counters().fragments, 2u);

    feed(*s, from_host(ipv4(kHostIp, kOtherIp, 1, ping)));             // another address
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 1, ping), kOtherMac));  // another MAC
    feed(*s, from_host(ipv4(0, kBoardIp, 1, ping)));                   // no source address
    CHECK_EQ(s->counters().not_for_us, 3u);

    Bytes truncated = from_host(ipv4(kHostIp, kBoardIp, 1, ping));
    truncated.resize(truncated.size() - 4);
    feed(*s, truncated);
    Bytes version6 = from_host(ipv4(kHostIp, kBoardIp, 1, ping));
    version6[14] = 0x65;
    feed(*s, version6);
    feed(*s, Bytes(10, 0));  // shorter than an Ethernet header
    CHECK_EQ(s->counters().malformed, 3u);

    feed(*s, eth(kBoardMac, kHostMac, 0x86DD, Bytes(40, 0)));  // IPv6
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 6, Bytes(20, 0))));  // TCP
    CHECK_EQ(s->counters().other_protocol, 2u);
    CHECK(take(*s).empty());

    IpOptions options;
    options.words = 6;
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 1, ping, options)));
    CHECK_EQ(take(*s).size(), 1u);
    Bytes with_padding = from_host(ipv4(kHostIp, kBoardIp, 1, ping));
    with_padding.resize(with_padding.size() + 10, 0);
    feed(*s, with_padding);
    CHECK_EQ(take(*s).size(), 1u);
}

TEST(net_delivers_udp_to_the_ports_it_listens_on)
{
    auto s = quiet_stack();
    CHECK(s->listen(9555));
    CHECK(s->listen(7));
    const Bytes hello = {1, 2, 3, 4, 5};
    Datagram d;

    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 17, udp(kHostIp, kBoardIp, 50000, 9555, hello))));
    REQUIRE(s->poll_datagram(d));
    CHECK_EQ(d.from.ip, kHostIp);
    CHECK_EQ(d.from.port, 50000);
    CHECK_EQ(d.port, 9555);
    CHECK(!d.broadcast);
    REQUIRE_EQ(d.length, 5);
    CHECK_BYTES(d.data, hello.data(), 5);

    feed(*s, eth(kAllMac, kHostMac, kIpv4, ipv4(kHostIp, kBroadcast, 17, udp(kHostIp, kBroadcast, 50000, 9555, hello))));
    feed(*s, eth(kAllMac, kHostMac, kIpv4,
                 ipv4(kHostIp, kSubnetBroadcast, 17, udp(kHostIp, kSubnetBroadcast, 50000, 9555, hello))));
    REQUIRE(s->poll_datagram(d));
    CHECK(d.broadcast);
    REQUIRE(s->poll_datagram(d));
    CHECK(d.broadcast);

    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 17, udp(kHostIp, kBoardIp, 50000, 7, hello, false))));
    REQUIRE(s->poll_datagram(d));
    CHECK_EQ(d.port, 7);

    // A UDP length shorter than the IPv4 payload: the bytes past it are not part of the datagram.
    Bytes short_length = udp(kHostIp, kBoardIp, 50000, 7, hello, false);
    short_length[5] = 8 + 3;
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 17, short_length)));
    REQUIRE(s->poll_datagram(d));
    CHECK_EQ(d.length, 3);

    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 17, udp(kHostIp, kBoardIp, 50000, 9, hello))));
    CHECK(!s->poll_datagram(d));
    CHECK_EQ(s->counters().udp_no_port, 1u);

    Bytes bad = udp(kHostIp, kBoardIp, 50000, 9555, hello);
    bad[8] = static_cast<uint8_t>(bad[8] ^ 0xFF);
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 17, bad)));
    CHECK_EQ(s->counters().bad_checksum, 1u);
    Bytes too_long = udp(kHostIp, kBoardIp, 50000, 9555, hello, false);
    too_long[5] = static_cast<uint8_t>(too_long[5] + 1);
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 17, too_long)));
    CHECK_EQ(s->counters().malformed, 1u);
    CHECK(!s->poll_datagram(d));
    CHECK_EQ(s->counters().udp_in, 5u);
}

TEST(net_counts_datagrams_beyond_its_queue)
{
    auto s = quiet_stack();
    s->listen(9555);
    for (size_t i = 0; i < Stack::kRxDatagrams + 1; ++i) {
        const Bytes data = {static_cast<uint8_t>(i)};
        feed(*s, from_host(ipv4(kHostIp, kBoardIp, 17, udp(kHostIp, kBoardIp, 50000, 9555, data))));
    }
    CHECK_EQ(s->counters().queue_full, 1u);
    Datagram d;
    for (size_t i = 0; i < Stack::kRxDatagrams; ++i) {
        REQUIRE(s->poll_datagram(d));
        CHECK_EQ(d.data[0], static_cast<uint8_t>(i));
    }
    CHECK(!s->poll_datagram(d));
}

TEST(net_listens_on_at_most_four_ports)
{
    auto s = std::make_unique<Stack>(board_config());
    CHECK(s->listen(1));
    CHECK(s->listen(2));
    CHECK(s->listen(3));
    CHECK(s->listen(4));
    CHECK(!s->listen(5));
    CHECK(s->listen(2));  // already
}

TEST(net_sends_udp_to_a_neighbor_it_heard_from)
{
    auto s = quiet_stack();
    s->listen(9555);
    feed(*s, from_host(ipv4(kHostIp, kBoardIp, 17, udp(kHostIp, kBoardIp, 50000, 9555, {1}))));
    Datagram d;
    REQUIRE(s->poll_datagram(d));
    const char reply[] = "challenge";
    CHECK(s->send_udp(9555, d.from, reply, 9, 3'000'100));
    const auto out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    REQUIRE_EQ(out[0].size(), 60u);  // 51 bytes, padded
    for (size_t i = 51; i < 60; ++i) CHECK_EQ(out[0][i], 0);
    const UdpOut u = parse_udp(out[0]);
    CHECK_BYTES(u.destination_mac.data(), kHostMac, 6);
    CHECK(u.ip_checksum_ok);
    CHECK(u.udp_checksum_ok);
    CHECK_EQ(u.source, kBoardIp);
    CHECK_EQ(u.destination, kHostIp);
    CHECK_EQ(u.from_port, 9555);
    CHECK_EQ(u.to_port, 50000);
    CHECK_EQ(u.ttl, 64);
    CHECK_EQ(u.flags, 0x4000);
    REQUIRE_EQ(u.data.size(), 9u);
    CHECK_BYTES(u.data.data(), reply, 9);
    CHECK_EQ(s->counters().udp_out, 1u);

    const Bytes big(kMaxUdpPayload, 0xA5);  // a full-size datagram
    CHECK(s->send_udp(9555, d.from, big.data(), big.size(), 3'000'200));
    const auto full = take(*s);
    REQUIRE_EQ(full.size(), 1u);
    CHECK_EQ(full[0].size(), kMaxFrame);
    CHECK(parse_udp(full[0]).udp_checksum_ok);
    CHECK(!s->send_udp(9555, d.from, big.data(), big.size() + 1, 3'000'300));
}

TEST(net_resolves_an_unknown_neighbor_before_sending)
{
    auto s = quiet_stack();
    CHECK(s->send_udp(9556, {kHostIp, 40000}, "one", 3, 3'000'000));
    CHECK(s->send_udp(9556, {kHostIp, 40000}, "two", 3, 3'000'100));  // replaces "one"
    auto out = take(*s);
    REQUIRE_EQ(out.size(), 1u);  // one request for both
    CHECK(out[0] == padded(eth(kAllMac, kBoardMac, kArp, arp(1, kBoardMac, kBoardIp, kNoMac, kHostIp))));
    CHECK_EQ(s->counters().unresolved, 1u);

    feed(*s, eth(kBoardMac, kHostMac, kArp, arp(2, kHostMac, kHostIp, kBoardMac, kBoardIp)), 3'000'500);
    out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    const UdpOut u = parse_udp(out[0]);
    CHECK_BYTES(u.destination_mac.data(), kHostMac, 6);
    CHECK(u.udp_checksum_ok);
    CHECK_EQ(u.to_port, 40000);
    REQUIRE_EQ(u.data.size(), 3u);
    CHECK_BYTES(u.data.data(), "two", 3);

    CHECK(s->send_udp(9556, {kHostIp, 40000}, "three", 5, 3'001'000));
    CHECK_EQ(take(*s).size(), 1u);
    CHECK_EQ(s->counters().arp_requests, 3u);  // two announcements and one request
}

TEST(net_gives_up_on_a_silent_neighbor_after_three_requests)
{
    auto s = quiet_stack();
    const uint32_t t0 = 5'000'000;
    CHECK(s->send_udp(9556, {kOtherIp, 40000}, "x", 1, t0));
    CHECK_EQ(take(*s).size(), 1u);
    uint32_t deadline = 0;
    REQUIRE(s->poll_timeout(deadline));
    CHECK_EQ(deadline, t0 + Stack::kArpRetryUs);
    s->handle_timeout(deadline - 1);
    CHECK(take(*s).empty());
    s->handle_timeout(t0 + Stack::kArpRetryUs);
    CHECK_EQ(take(*s).size(), 1u);
    s->handle_timeout(t0 + 2 * Stack::kArpRetryUs);
    CHECK_EQ(take(*s).size(), 1u);
    Event e;
    CHECK(!s->poll_event(e));
    s->handle_timeout(t0 + 3 * Stack::kArpRetryUs);
    CHECK(take(*s).empty());
    REQUIRE(s->poll_event(e));
    CHECK(e.kind == EventKind::Unreachable);
    CHECK_EQ(e.ip, kOtherIp);
    CHECK_EQ(s->counters().unresolved, 1u);
    CHECK(!s->poll_timeout(deadline));
}

TEST(net_sends_off_the_subnet_through_the_gateway)
{
    auto s = quiet_stack();
    CHECK(s->send_udp(9555, {kFarIp, 9000}, "x", 1, 3'000'000));
    auto out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK(out[0] == padded(eth(kAllMac, kBoardMac, kArp, arp(1, kBoardMac, kBoardIp, kNoMac, kRouterIp))));
    feed(*s, eth(kBoardMac, kRouterMac, kArp, arp(2, kRouterMac, kRouterIp, kBoardMac, kBoardIp)), 3'000'100);
    out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    const UdpOut u = parse_udp(out[0]);
    CHECK_BYTES(u.destination_mac.data(), kRouterMac, 6);
    CHECK_EQ(u.destination, kFarIp);

    // A far host's ping arrives from the router's MAC; the reply goes back through the router.
    feed(*s, eth(kBoardMac, kRouterMac, kIpv4, ipv4(kFarIp, kBoardIp, 1, icmp(8, 7, 7, Bytes(8, 0)))), 3'000'200);
    out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK_BYTES(out[0].data(), kRouterMac, 6);
    CHECK_EQ(get32(out[0], 30), kFarIp);

    auto t = quiet_stack(0);  // no gateway
    CHECK(!t->send_udp(9555, {kFarIp, 9000}, "x", 1, 3'000'000));
    CHECK_EQ(t->counters().no_route, 1u);
    CHECK(take(*t).empty());
}

TEST(net_forgets_neighbors_five_minutes_after_last_hearing_them)
{
    auto s = quiet_stack();
    feed(*s, ping_from_host(), 3'000'000);
    take(*s);
    uint32_t deadline = 0;
    REQUIRE(s->poll_timeout(deadline));
    CHECK_EQ(deadline, 3'000'000u + Stack::kArpLifetimeUs);
    s->handle_timeout(deadline - 1);
    CHECK(s->send_udp(9555, {kHostIp, 50000}, "x", 1, deadline - 1));
    auto out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK_EQ(get16(out[0], 12), kIpv4);
    s->handle_timeout(deadline);
    CHECK(!s->poll_timeout(deadline));
    CHECK(s->send_udp(9555, {kHostIp, 50000}, "x", 1, deadline + 1));
    out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK_EQ(get16(out[0], 12), kArp);  // asks again
}

TEST(net_replaces_the_stalest_neighbor_when_full)
{
    auto s = quiet_stack();
    size_t replies = 0;
    for (size_t i = 0; i <= Stack::kArpEntries; ++i) {  // one more neighbor than fits
        const uint8_t mac[6] = {0x02, 0, 0, 0, 1, static_cast<uint8_t>(i)};
        const uint32_t ip = static_cast<uint32_t>(0xC0A80164u + i);  // 192.168.1.100 + i
        feed(*s, eth(kBoardMac, mac, kIpv4, ipv4(ip, kBoardIp, 1, icmp(8, 1, 1, Bytes(8, 0)))),
             static_cast<uint32_t>(3'000'000u + i * 1000u));
        replies += take(*s).size();
    }
    CHECK_EQ(replies, Stack::kArpEntries + 1);
    // The second and the newest are still known.
    CHECK(s->send_udp(9555, {0xC0A80165u, 1}, "x", 1, 3'100'000));
    CHECK(s->send_udp(9555, {0xC0A8016Cu, 1}, "x", 1, 3'100'000));
    auto out = take(*s);
    REQUIRE_EQ(out.size(), 2u);
    CHECK_EQ(get16(out[0], 12), kIpv4);
    CHECK_EQ(get16(out[1], 12), kIpv4);
    // The first was forgotten, so it is asked for (which takes the next stalest entry's place).
    CHECK(s->send_udp(9555, {0xC0A80164u, 1}, "x", 1, 3'100'000));
    out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK_EQ(get16(out[0], 12), kArp);
}

TEST(net_link_down_forgets_neighbors_and_queued_frames)
{
    auto s = up_stack();  // its announcement still queued
    feed(*s, ping_from_host());
    s->set_link(false, 3'000'100);
    CHECK(take(*s).empty());
    CHECK(!s->send_udp(9555, {kHostIp, 50000}, "x", 1, 3'000'200));
    CHECK_EQ(s->counters().no_route, 1u);
    uint32_t deadline = 0;
    CHECK(!s->poll_timeout(deadline));

    s->set_link(true, 4'000'000);
    auto out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK_EQ(get16(out[0], 12), kArp);  // the announcement again
    CHECK(s->send_udp(9555, {kHostIp, 50000}, "x", 1, 4'000'100));
    out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK_EQ(get16(out[0], 12), kArp);  // the host was forgotten
}

TEST(net_counts_frames_beyond_its_transmit_queue)
{
    auto s = quiet_stack();
    feed(*s, ping_from_host());
    take(*s);
    int accepted = 0;
    for (int i = 0; i < 8; ++i) accepted += s->send_udp(9555, {kHostIp, 50000}, "x", 1, 3'000'100) ? 1 : 0;
    CHECK_EQ(accepted, static_cast<int>(Stack::kTxFrames));
    CHECK_EQ(s->counters().queue_full, 2u);
    CHECK_EQ(s->queued(), Stack::kTxFrames);
    CHECK_EQ(take(*s).size(), Stack::kTxFrames);
    CHECK_EQ(s->queued(), 0u);
    // A frame longer than the caller's buffer is dropped.
    const Bytes data(100, 0);
    CHECK(s->send_udp(9555, {kHostIp, 50000}, data.data(), data.size(), 3'000'200));
    uint8_t small[60];
    CHECK_EQ(s->poll_transmit(small, sizeof small), 0u);
    CHECK_EQ(s->counters().queue_full, 3u);
}

TEST(net_without_an_address_answers_nothing)
{
    Config c = board_config();
    c.address = 0;
    auto s = std::make_unique<Stack>(c);
    s->set_link(true, 1000);
    CHECK(take(*s).empty());
    feed(*s, eth(kAllMac, kHostMac, kArp, arp(1, kHostMac, kHostIp, kNoMac, 0)));
    feed(*s, ping_from_host());
    CHECK(take(*s).empty());
    CHECK_EQ(s->counters().not_for_us, 2u);
    CHECK(!s->send_udp(9555, {kHostIp, 50000}, "x", 1, 3'000'000));
    uint32_t deadline = 0;
    CHECK(!s->poll_timeout(deadline));
}

TEST(net_timers_work_across_the_clock_wrap)
{
    const uint32_t t0 = 0xFFFFFFFFu - 500'000;  // half a second before the 32-bit clock wraps
    auto s = up_stack(t0);
    CHECK_EQ(take(*s).size(), 1u);
    uint32_t deadline = 0;
    REQUIRE(s->poll_timeout(deadline));
    CHECK_EQ(deadline, t0 + Stack::kAnnounceIntervalUs);
    s->handle_timeout(t0 + 1'000'000);  // past the wrap, before the deadline
    CHECK(take(*s).empty());
    s->handle_timeout(t0 + Stack::kAnnounceIntervalUs);
    CHECK_EQ(take(*s).size(), 1u);

    const uint32_t heard = t0 + 3'000'000;
    feed(*s, ping_from_host(), heard);
    CHECK_EQ(take(*s).size(), 1u);
    s->handle_timeout(heard + Stack::kArpLifetimeUs - 1);
    CHECK(s->send_udp(9555, {kHostIp, 50000}, "x", 1, heard + Stack::kArpLifetimeUs - 1));
    const auto out = take(*s);
    REQUIRE_EQ(out.size(), 1u);
    CHECK_EQ(get16(out[0], 12), kIpv4);
}
