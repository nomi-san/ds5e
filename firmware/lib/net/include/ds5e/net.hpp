// A minimal IPv4 stack for the ds5e board, sans-IO. MIT License.
//
// Ethernet II frames in and out: ARP (answers requests for our address, keeps a small cache, announces
// the address when the link comes up and notices another host using it), IPv4 without fragments,
// ICMP echo replies, and UDP on the ports the caller listens on. Nothing here touches hardware, reads
// a clock or allocates: the caller passes received frames, link changes and the time in, and polls
// frames to send, received datagrams and events out. Times are microseconds on the free-running
// 32-bit clock of ds5e/types.hpp; addresses are in host byte order, like ds5e::Endpoint.
#pragma once

#include <cstddef>
#include <cstdint>

#include "ds5e/types.hpp"

namespace ds5e::net {

constexpr size_t   kMacSize = 6;
constexpr size_t   kEthHeader = 14;
constexpr size_t   kMaxFrame = 1514;       // Ethernet II without the FCS
constexpr size_t   kMinFrame = 60;         // shorter frames are padded on the way out
constexpr size_t   kMaxUdpPayload = 1472;  // 1500 bytes of IPv4 minus the IPv4 and UDP headers
constexpr uint32_t kBroadcast = 0xFFFFFFFFu;

struct Config {
    uint8_t  mac[kMacSize] = {};
    uint32_t address = 0;  // 0: no address, and the stack answers nothing
    uint32_t netmask = 0;
    uint32_t gateway = 0;  // 0: none, so only the local subnet is reachable
};

// A UDP datagram for one of the ports the caller listens on.
struct Datagram {
    Endpoint from;               // the sender's address and port
    uint16_t port = 0;           // the port it was sent to
    bool     broadcast = false;  // sent to 255.255.255.255 or to the subnet's broadcast address
    uint16_t length = 0;
    uint8_t  data[kMaxUdpPayload] = {};
};

enum class EventKind : uint8_t {
    AddressConflict,  // another host uses our address: ip is ours, mac is the other host's
    Unreachable,      // ip never answered ARP; a datagram waiting for it was dropped
};

struct Event {
    EventKind kind = EventKind::AddressConflict;
    uint32_t  ip = 0;
    uint8_t   mac[kMacSize] = {};
};

struct Counters {
    uint32_t frames_in = 0;       // frames passed to handle_frame()
    uint32_t frames_out = 0;      // frames handed out by poll_transmit()
    uint32_t not_for_us = 0;      // another destination, a source we never answer, or no address
    uint32_t malformed = 0;       // too short, inconsistent lengths, or bad header fields
    uint32_t bad_checksum = 0;    // IPv4 header, ICMP or UDP checksum
    uint32_t fragments = 0;       // IPv4 fragments, which are never reassembled
    uint32_t other_protocol = 0;  // EtherTypes, IP protocols and ICMP types the stack ignores
    uint32_t arp_answered = 0;    // requests for our address answered
    uint32_t arp_requests = 0;    // requests and announcements sent
    uint32_t icmp_echoes = 0;     // echo requests answered
    uint32_t udp_in = 0;          // datagrams delivered by poll_datagram()
    uint32_t udp_no_port = 0;     // datagrams to ports nobody listens on
    uint32_t udp_out = 0;         // datagrams accepted by send_udp()
    uint32_t no_route = 0;        // sends refused: no address, link down, or no gateway for them
    uint32_t unresolved = 0;      // datagrams dropped for want of an ARP answer
    uint32_t queue_full = 0;      // frames or datagrams dropped because a queue was full
};

class Stack {
public:
    static constexpr size_t   kArpEntries = 8;
    static constexpr size_t   kMaxPorts = 4;
    static constexpr size_t   kTxFrames = 6;
    static constexpr size_t   kRxDatagrams = 4;
    static constexpr uint32_t kArpLifetimeUs = 300'000'000;  // 5 min after the neighbor was last heard
    static constexpr uint32_t kArpRetryUs = 1'000'000;
    static constexpr int      kArpAttempts = 3;
    static constexpr uint32_t kAnnounceIntervalUs = 2'000'000;
    static constexpr int      kAnnouncements = 2;                // RFC 5227 §2.3
    static constexpr uint32_t kConflictHoldoffUs = 10'000'000;  // one AddressConflict per 10 s

    explicit Stack(const Config& config);

    // Delivers datagrams to `port` through poll_datagram(). False when kMaxPorts ports are taken.
    bool listen(uint16_t port);

    // Link changes from the PHY. Going up announces our address; going down forgets every
    // neighbor and drops whatever waits to be sent.
    void set_link(bool up, uint32_t now_us);

    // A received frame, without its FCS.
    void handle_frame(const uint8_t* frame, size_t length, uint32_t now_us);

    // ARP retries, cache expiry and announcements; call once poll_timeout()'s deadline is reached.
    void handle_timeout(uint32_t now_us);

    // Queues a datagram from our address and `from_port` to `to`. When `to` (or the gateway for it)
    // is not resolved yet, an ARP request goes out and the datagram waits for the answer, replacing
    // any datagram already waiting. False when it is dropped: no address, link down, no route, a
    // full queue, or more than kMaxUdpPayload bytes.
    bool send_udp(uint16_t from_port, const Endpoint& to, const void* data, size_t length, uint32_t now_us);

    // The next frame to send, oldest first: copies it to `out` and returns its length, 0 when none.
    // A frame longer than `capacity` is dropped (and counted as queue_full).
    size_t poll_transmit(uint8_t* out, size_t capacity);
    bool   poll_datagram(Datagram& out);
    bool   poll_event(Event& out);
    bool   poll_timeout(uint32_t& deadline_us) const;  // false: nothing is timed until the next input

    // Frames waiting for poll_transmit(). Low-priority senders (logs) wait for 0, so that they never
    // take the queue from answers.
    size_t queued() const { return tx_count_; }

    const Counters& counters() const { return counters_; }
    const Config&   config() const { return config_; }
    bool            link_up() const { return link_up_; }

private:
    struct Neighbor {
        uint32_t ip = 0;  // 0: free
        uint8_t  mac[kMacSize] = {};
        bool     resolved = false;
        uint8_t  attempts = 0;  // requests sent while unresolved
        uint32_t stamp_us = 0;  // resolved: last confirmed; unresolved: when the next request is due
    };

    struct Frame {
        uint16_t length = 0;
        uint8_t  data[kMaxFrame] = {};
    };

    bool     on_subnet(uint32_t ip) const;
    uint32_t subnet_broadcast() const;
    bool     is_broadcast(uint32_t ip) const;

    void handle_arp(const uint8_t* arp, size_t length, uint32_t now_us);
    void handle_ipv4(const uint8_t* eth_source, const uint8_t* ip, size_t length, uint32_t now_us);
    void handle_icmp(uint32_t source, const uint8_t* icmp, size_t length, bool broadcast, uint32_t now_us);
    void handle_udp(uint32_t source, uint32_t destination, const uint8_t* udp, size_t length, bool broadcast);

    Neighbor* find(uint32_t ip);
    Neighbor* allocate(uint32_t ip, uint32_t now_us);  // a free entry, else the stalest one
    void      learn(uint32_t ip, const uint8_t* mac, uint32_t now_us);
    void      resolve(uint32_t ip, uint32_t now_us);
    void      send_arp(uint16_t op, const uint8_t* target_mac, uint32_t sender_ip, uint32_t target_ip,
                       const uint8_t* eth_destination);
    void      announce();
    void      conflict(const uint8_t* mac, uint32_t now_us);

    size_t start_ipv4(uint32_t destination, uint8_t protocol, size_t payload_length);  // into scratch_
    bool   emit(uint32_t destination, uint32_t now_us);                                // scratch_ out
    bool   enqueue(const uint8_t* frame, size_t length);
    void   drop_held();

    Config   config_;
    Counters counters_;
    bool     link_up_ = false;
    uint16_t next_ip_id_ = 1;

    uint16_t ports_[kMaxPorts] = {};
    size_t   port_count_ = 0;

    Neighbor neighbors_[kArpEntries];

    Frame    scratch_;  // the frame being built
    Frame    held_;     // a frame waiting for ARP; length 0: none
    uint32_t held_hop_ = 0;

    Frame  tx_[kTxFrames];
    size_t tx_head_ = 0;
    size_t tx_count_ = 0;

    Datagram rx_[kRxDatagrams];
    size_t   rx_head_ = 0;
    size_t   rx_count_ = 0;

    Ring<Event, 4> events_;
    bool           conflict_reported_ = false;
    uint32_t       conflict_at_us_ = 0;

    int      announcements_left_ = 0;
    uint32_t announce_at_us_ = 0;
};

// The Internet checksum (RFC 1071): add any number of chunks, all but the last of even length, then
// finish. Verifying a block that holds its checksum finishes to 0.
uint32_t checksum_add(uint32_t sum, const uint8_t* data, size_t length);
uint16_t checksum_finish(uint32_t sum);

}  // namespace ds5e::net
