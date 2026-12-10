// A minimal IPv4 stack for the ds5e board, sans-IO. MIT License.
//
// References: RFC 826 (ARP), RFC 5227 (announcements and conflicts), RFC 791 (IPv4), RFC 792 (ICMP
// echo), RFC 768 (UDP), RFC 1071 (the checksum).
#include "ds5e/net.hpp"

#include <cstring>

namespace ds5e::net {
namespace {

constexpr uint16_t kTypeIpv4 = 0x0800;
constexpr uint16_t kTypeArp = 0x0806;
constexpr uint16_t kArpRequest = 1;
constexpr uint16_t kArpReply = 2;
constexpr size_t   kArpSize = 28;
constexpr size_t   kIpv4Header = 20;
constexpr size_t   kIcmpHeader = 8;
constexpr size_t   kUdpHeader = 8;
constexpr uint8_t  kProtoIcmp = 1;
constexpr uint8_t  kProtoUdp = 17;
constexpr uint8_t  kIcmpEchoReply = 0;
constexpr uint8_t  kIcmpEchoRequest = 8;
constexpr uint8_t  kTtl = 64;
constexpr uint16_t kDontFragment = 0x4000;
constexpr uint8_t  kBroadcastMac[kMacSize] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr uint8_t  kZeroMac[kMacSize] = {};

uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }

uint32_t get32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 |
           static_cast<uint32_t>(p[2]) << 8 | static_cast<uint32_t>(p[3]);
}

void put16(uint8_t* p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}

void put32(uint8_t* p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

bool same_mac(const uint8_t* a, const uint8_t* b) { return std::memcmp(a, b, kMacSize) == 0; }
bool group_mac(const uint8_t* mac) { return (mac[0] & 1) != 0; }  // broadcast or multicast
bool multicast_ip(uint32_t ip) { return (ip >> 28) == 0xE; }

// The sum of the UDP pseudo-header (RFC 768): source, destination, protocol and UDP length.
uint32_t pseudo_header(uint32_t source, uint32_t destination, uint8_t protocol, size_t length)
{
    return (source >> 16) + (source & 0xFFFF) + (destination >> 16) + (destination & 0xFFFF) + protocol +
           static_cast<uint32_t>(length);
}

}  // namespace

uint32_t checksum_add(uint32_t sum, const uint8_t* data, size_t length)
{
    size_t i = 0;
    for (; i + 1 < length; i += 2) sum += static_cast<uint32_t>(data[i]) << 8 | static_cast<uint32_t>(data[i + 1]);
    if (i < length) sum += static_cast<uint32_t>(data[i]) << 8;
    return sum;
}

uint16_t checksum_finish(uint32_t sum)
{
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return static_cast<uint16_t>(~sum & 0xFFFF);
}

Stack::Stack(const Config& config) : config_(config) {}

bool Stack::listen(uint16_t port)
{
    for (size_t i = 0; i < port_count_; ++i) {
        if (ports_[i] == port) return true;
    }
    if (port_count_ == kMaxPorts) return false;
    ports_[port_count_++] = port;
    return true;
}

bool Stack::on_subnet(uint32_t ip) const { return (ip & config_.netmask) == (config_.address & config_.netmask); }

uint32_t Stack::subnet_broadcast() const { return config_.address | ~config_.netmask; }

bool Stack::is_broadcast(uint32_t ip) const
{
    // /31 and /32 have no broadcast address of their own (RFC 3021).
    return ip == kBroadcast || (~config_.netmask > 1 && ip == subnet_broadcast());
}

void Stack::set_link(bool up, uint32_t now_us)
{
    if (up == link_up_) return;
    link_up_ = up;
    if (!up) {
        for (Neighbor& n : neighbors_) n = Neighbor();
        drop_held();
        tx_head_ = tx_count_ = 0;
        announcements_left_ = 0;
        return;
    }
    if (!config_.address) return;
    announcements_left_ = kAnnouncements;
    announce_at_us_ = now_us;
    handle_timeout(now_us);  // the first announcement goes out at once
}

void Stack::handle_frame(const uint8_t* frame, size_t length, uint32_t now_us)
{
    ++counters_.frames_in;
    if (length < kEthHeader || length > kMaxFrame) {
        ++counters_.malformed;
        return;
    }
    if (!config_.address || (!same_mac(frame, config_.mac) && !same_mac(frame, kBroadcastMac))) {
        ++counters_.not_for_us;
        return;
    }
    const uint16_t type = get16(frame + 12);
    if (type == kTypeArp) {
        handle_arp(frame + kEthHeader, length - kEthHeader, now_us);
    } else if (type == kTypeIpv4) {
        handle_ipv4(frame + kMacSize, frame + kEthHeader, length - kEthHeader, now_us);
    } else {
        ++counters_.other_protocol;
    }
}

void Stack::handle_arp(const uint8_t* arp, size_t length, uint32_t now_us)
{
    if (length < kArpSize || get16(arp) != 1 || get16(arp + 2) != kTypeIpv4 || arp[4] != kMacSize || arp[5] != 4) {
        ++counters_.malformed;
        return;
    }
    const uint16_t op = get16(arp + 6);
    const uint8_t* sender_mac = arp + 8;
    const uint32_t sender_ip = get32(arp + 14);
    const uint32_t target_ip = get32(arp + 24);
    if ((op != kArpRequest && op != kArpReply) || group_mac(sender_mac)) {
        ++counters_.malformed;
        return;
    }
    if (same_mac(sender_mac, config_.mac)) {  // our own announcement, seen again
        ++counters_.not_for_us;
        return;
    }
    if (sender_ip == config_.address) {
        conflict(sender_mac, now_us);
        return;
    }
    const bool for_us = target_ip == config_.address;
    // RFC 826: refresh a neighbor we know; add the sender when the packet is meant for us. A probe
    // (sender 0.0.0.0) teaches nothing but is still answered, which defends our address.
    if (sender_ip && on_subnet(sender_ip) && !is_broadcast(sender_ip) && !multicast_ip(sender_ip) &&
        (for_us || find(sender_ip))) {
        learn(sender_ip, sender_mac, now_us);
    }
    if (op == kArpRequest && for_us) {
        send_arp(kArpReply, sender_mac, config_.address, sender_ip, sender_mac);
        ++counters_.arp_answered;
    }
}

void Stack::handle_ipv4(const uint8_t* eth_source, const uint8_t* ip, size_t length, uint32_t now_us)
{
    if (length < kIpv4Header || (ip[0] >> 4) != 4) {
        ++counters_.malformed;
        return;
    }
    const size_t header = static_cast<size_t>(ip[0] & 0x0F) * 4;
    const size_t total = get16(ip + 2);
    if (header < kIpv4Header || total < header || total > length) {  // bytes past `total` are padding
        ++counters_.malformed;
        return;
    }
    if (checksum_finish(checksum_add(0, ip, header)) != 0) {
        ++counters_.bad_checksum;
        return;
    }
    if ((get16(ip + 6) & 0x3FFF) != 0) {  // more fragments, or a fragment offset
        ++counters_.fragments;
        return;
    }
    const uint32_t source = get32(ip + 12);
    const uint32_t destination = get32(ip + 16);
    const bool broadcast = is_broadcast(destination);
    if ((destination != config_.address && !broadcast) || !source || source == config_.address ||
        is_broadcast(source) || multicast_ip(source) || group_mac(eth_source)) {
        ++counters_.not_for_us;
        return;
    }
    // A neighbor on our subnet sent this from its own MAC: no ARP needed to answer it.
    if (on_subnet(source)) learn(source, eth_source, now_us);

    const uint8_t* payload = ip + header;
    const size_t payload_length = total - header;
    switch (ip[9]) {
    case kProtoIcmp: handle_icmp(source, payload, payload_length, broadcast, now_us); break;
    case kProtoUdp: handle_udp(source, destination, payload, payload_length, broadcast); break;
    default: ++counters_.other_protocol; break;
    }
}

void Stack::handle_icmp(uint32_t source, const uint8_t* icmp, size_t length, bool broadcast, uint32_t now_us)
{
    if (length < kIcmpHeader) {
        ++counters_.malformed;
        return;
    }
    if (checksum_finish(checksum_add(0, icmp, length)) != 0) {
        ++counters_.bad_checksum;
        return;
    }
    if (icmp[0] != kIcmpEchoRequest || icmp[1] != 0) {
        ++counters_.other_protocol;
        return;
    }
    if (broadcast) {  // no answers to broadcast pings
        ++counters_.not_for_us;
        return;
    }
    const size_t offset = start_ipv4(source, kProtoIcmp, length);
    uint8_t* reply = scratch_.data + offset;
    std::memcpy(reply, icmp, length);  // same identifier, sequence number and data
    reply[0] = kIcmpEchoReply;
    put16(reply + 2, 0);
    put16(reply + 2, checksum_finish(checksum_add(0, reply, length)));
    if (emit(source, now_us)) ++counters_.icmp_echoes;
}

void Stack::handle_udp(uint32_t source, uint32_t destination, const uint8_t* udp, size_t length, bool broadcast)
{
    if (length < kUdpHeader) {
        ++counters_.malformed;
        return;
    }
    const size_t udp_length = get16(udp + 4);
    if (udp_length < kUdpHeader || udp_length > length || udp_length - kUdpHeader > kMaxUdpPayload) {
        ++counters_.malformed;
        return;
    }
    if (get16(udp + 6) != 0 &&  // 0: the sender computed no checksum
        checksum_finish(checksum_add(pseudo_header(source, destination, kProtoUdp, udp_length), udp, udp_length)) != 0) {
        ++counters_.bad_checksum;
        return;
    }
    const uint16_t port = get16(udp + 2);
    bool listening = false;
    for (size_t i = 0; i < port_count_; ++i) listening = listening || ports_[i] == port;
    if (!listening) {
        ++counters_.udp_no_port;
        return;
    }
    if (rx_count_ == kRxDatagrams) {
        ++counters_.queue_full;
        return;
    }
    Datagram& d = rx_[(rx_head_ + rx_count_) % kRxDatagrams];
    d.from.ip = source;
    d.from.port = get16(udp);
    d.port = port;
    d.broadcast = broadcast;
    d.length = static_cast<uint16_t>(udp_length - kUdpHeader);
    std::memcpy(d.data, udp + kUdpHeader, d.length);
    ++rx_count_;
    ++counters_.udp_in;
}

Stack::Neighbor* Stack::find(uint32_t ip)
{
    for (Neighbor& n : neighbors_) {
        if (n.ip && n.ip == ip) return &n;
    }
    return nullptr;
}

Stack::Neighbor* Stack::allocate(uint32_t ip, uint32_t now_us)
{
    Neighbor* victim = nullptr;
    for (Neighbor& n : neighbors_) {
        if (!n.ip) {
            victim = &n;
            break;
        }
        // Otherwise the neighbor heard from longest ago; unresolved ones only when all are.
        if (!victim || (n.resolved && (!victim->resolved || now_us - n.stamp_us > now_us - victim->stamp_us)))
            victim = &n;
    }
    if (victim->ip && !victim->resolved && held_.length && held_hop_ == victim->ip) drop_held();
    *victim = Neighbor();
    victim->ip = ip;
    return victim;
}

void Stack::learn(uint32_t ip, const uint8_t* mac, uint32_t now_us)
{
    Neighbor* n = find(ip);
    if (!n) n = allocate(ip, now_us);
    std::memcpy(n->mac, mac, kMacSize);
    n->resolved = true;
    n->attempts = 0;
    n->stamp_us = now_us;
    if (held_.length && held_hop_ == ip) {
        std::memcpy(held_.data, mac, kMacSize);
        enqueue(held_.data, held_.length);
        held_.length = 0;
    }
}

void Stack::resolve(uint32_t ip, uint32_t now_us)
{
    Neighbor* n = find(ip);
    if (n && !n->resolved) return;  // a request is out; handle_timeout() repeats it
    if (!n) n = allocate(ip, now_us);
    n->resolved = false;
    n->attempts = 1;
    n->stamp_us = now_us + kArpRetryUs;
    send_arp(kArpRequest, kZeroMac, config_.address, ip, kBroadcastMac);
    ++counters_.arp_requests;
}

void Stack::send_arp(uint16_t op, const uint8_t* target_mac, uint32_t sender_ip, uint32_t target_ip,
                     const uint8_t* eth_destination)
{
    uint8_t f[kMinFrame] = {};
    std::memcpy(f, eth_destination, kMacSize);
    std::memcpy(f + kMacSize, config_.mac, kMacSize);
    put16(f + 12, kTypeArp);
    uint8_t* arp = f + kEthHeader;
    put16(arp, 1);  // Ethernet
    put16(arp + 2, kTypeIpv4);
    arp[4] = 6;  // hardware address length
    arp[5] = 4;  // protocol address length
    put16(arp + 6, op);
    std::memcpy(arp + 8, config_.mac, kMacSize);
    put32(arp + 14, sender_ip);
    std::memcpy(arp + 18, target_mac, kMacSize);
    put32(arp + 24, target_ip);
    enqueue(f, sizeof f);
}

void Stack::announce()
{
    // RFC 5227 §2.3: an ARP request with our address as both sender and target.
    send_arp(kArpRequest, kZeroMac, config_.address, config_.address, kBroadcastMac);
    ++counters_.arp_requests;
}

void Stack::conflict(const uint8_t* mac, uint32_t now_us)
{
    if (conflict_reported_ && now_us - conflict_at_us_ < kConflictHoldoffUs) return;
    conflict_reported_ = true;
    conflict_at_us_ = now_us;
    Event e;
    e.kind = EventKind::AddressConflict;
    e.ip = config_.address;
    std::memcpy(e.mac, mac, kMacSize);
    events_.push_overwrite(e);
}

void Stack::handle_timeout(uint32_t now_us)
{
    for (Neighbor& n : neighbors_) {
        if (!n.ip) continue;
        if (n.resolved) {
            if (now_us - n.stamp_us >= kArpLifetimeUs) n = Neighbor();
            continue;
        }
        if (!time_reached(now_us, n.stamp_us)) continue;
        if (n.attempts < kArpAttempts) {
            ++n.attempts;
            n.stamp_us = now_us + kArpRetryUs;
            send_arp(kArpRequest, kZeroMac, config_.address, n.ip, kBroadcastMac);
            ++counters_.arp_requests;
            continue;
        }
        Event e;
        e.kind = EventKind::Unreachable;
        e.ip = n.ip;
        events_.push_overwrite(e);
        if (held_.length && held_hop_ == n.ip) drop_held();
        n = Neighbor();
    }
    if (announcements_left_ > 0 && time_reached(now_us, announce_at_us_)) {
        announce();
        --announcements_left_;
        announce_at_us_ = now_us + kAnnounceIntervalUs;
    }
}

bool Stack::send_udp(uint16_t from_port, const Endpoint& to, const void* data, size_t length, uint32_t now_us)
{
    if (length > kMaxUdpPayload || !to.ip || !to.port) return false;
    const size_t udp_length = kUdpHeader + length;
    const size_t offset = start_ipv4(to.ip, kProtoUdp, udp_length);
    uint8_t* udp = scratch_.data + offset;
    put16(udp, from_port);
    put16(udp + 2, to.port);
    put16(udp + 4, static_cast<uint16_t>(udp_length));
    put16(udp + 6, 0);
    if (length) std::memcpy(udp + kUdpHeader, data, length);
    const uint16_t sum =
        checksum_finish(checksum_add(pseudo_header(config_.address, to.ip, kProtoUdp, udp_length), udp, udp_length));
    put16(udp + 6, sum ? sum : 0xFFFF);  // 0 would mean "no checksum"
    if (!emit(to.ip, now_us)) return false;
    ++counters_.udp_out;
    return true;
}

size_t Stack::start_ipv4(uint32_t destination, uint8_t protocol, size_t payload_length)
{
    uint8_t* f = scratch_.data;
    std::memcpy(f + kMacSize, config_.mac, kMacSize);
    put16(f + 12, kTypeIpv4);
    uint8_t* ip = f + kEthHeader;
    const size_t total = kIpv4Header + payload_length;
    ip[0] = 0x45;  // version 4, 5 words of header
    ip[1] = 0;
    put16(ip + 2, static_cast<uint16_t>(total));
    put16(ip + 4, next_ip_id_);
    next_ip_id_ = static_cast<uint16_t>(next_ip_id_ + 1);
    put16(ip + 6, kDontFragment);
    ip[8] = kTtl;
    ip[9] = protocol;
    put16(ip + 10, 0);
    put32(ip + 12, config_.address);
    put32(ip + 16, destination);
    put16(ip + 10, checksum_finish(checksum_add(0, ip, kIpv4Header)));
    scratch_.length = static_cast<uint16_t>(kEthHeader + total);
    return kEthHeader + kIpv4Header;
}

bool Stack::emit(uint32_t destination, uint32_t now_us)
{
    if (!link_up_ || !config_.address || destination == config_.address) {
        ++counters_.no_route;
        return false;
    }
    uint8_t* f = scratch_.data;
    if (is_broadcast(destination)) {
        std::memcpy(f, kBroadcastMac, kMacSize);
        return enqueue(f, scratch_.length);
    }
    uint32_t hop = destination;
    if (!on_subnet(destination)) {
        if (!config_.gateway) {
            ++counters_.no_route;
            return false;
        }
        hop = config_.gateway;
    }
    if (const Neighbor* n = find(hop); n && n->resolved) {
        std::memcpy(f, n->mac, kMacSize);
        return enqueue(f, scratch_.length);
    }
    drop_held();  // only the newest datagram waits
    std::memcpy(held_.data, scratch_.data, scratch_.length);
    held_.length = scratch_.length;
    held_hop_ = hop;
    resolve(hop, now_us);
    return true;
}

bool Stack::enqueue(const uint8_t* frame, size_t length)
{
    if (tx_count_ == kTxFrames) {
        ++counters_.queue_full;
        return false;
    }
    Frame& f = tx_[(tx_head_ + tx_count_) % kTxFrames];
    std::memcpy(f.data, frame, length);
    if (length < kMinFrame) {
        std::memset(f.data + length, 0, kMinFrame - length);
        length = kMinFrame;
    }
    f.length = static_cast<uint16_t>(length);
    ++tx_count_;
    return true;
}

void Stack::drop_held()
{
    if (!held_.length) return;
    ++counters_.unresolved;
    held_.length = 0;
}

size_t Stack::poll_transmit(uint8_t* out, size_t capacity)
{
    while (tx_count_) {
        const Frame& f = tx_[tx_head_];
        tx_head_ = (tx_head_ + 1) % kTxFrames;
        --tx_count_;
        if (f.length > capacity) {
            ++counters_.queue_full;
            continue;
        }
        std::memcpy(out, f.data, f.length);
        ++counters_.frames_out;
        return f.length;
    }
    return 0;
}

bool Stack::poll_datagram(Datagram& out)
{
    if (!rx_count_) return false;
    const Datagram& d = rx_[rx_head_];
    out.from = d.from;
    out.port = d.port;
    out.broadcast = d.broadcast;
    out.length = d.length;
    std::memcpy(out.data, d.data, d.length);
    rx_head_ = (rx_head_ + 1) % kRxDatagrams;
    --rx_count_;
    return true;
}

bool Stack::poll_event(Event& out) { return events_.pop(out); }

bool Stack::poll_timeout(uint32_t& deadline_us) const
{
    bool any = false;
    const auto consider = [&](uint32_t t) {
        deadline_us = any ? earlier(deadline_us, t) : t;
        any = true;
    };
    for (const Neighbor& n : neighbors_) {
        if (n.ip) consider(n.resolved ? n.stamp_us + kArpLifetimeUs : n.stamp_us);
    }
    if (announcements_left_ > 0) consider(announce_at_us_);
    return any;
}

}  // namespace ds5e::net
