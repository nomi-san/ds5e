// The board on Ethernet. MIT License.
#include "network.h"

#include <Arduino.h>
#include <ds5e/net.hpp>
#include <ds5e/protocol.h>
#include <new>
#include <string.h>

#include "audio_relay.h"
#include "auth_pad.h"
#include "console.h"
#include "ds5_mirror.h"
#include "enet.h"
#include "host_link.h"

namespace network {
namespace {

using ds5e::net::Stack;

constexpr uint32_t kLogLeaseUs = 60'000'000;
constexpr size_t   kLogSubscribers = 2;
constexpr int      kLogLinesPerPoll = 2;
constexpr int      kFramesPerPoll = 8;
constexpr uint32_t kReportIntervalUs = 10'000'000;

struct Subscriber {
    ds5e::Endpoint to;
    uint32_t       until_us = 0;
    uint32_t       next_line = 0;
    bool           active = false;
};

alignas(Stack) uint8_t stack_storage[sizeof(Stack)];
Stack*                 stack = nullptr;
bool                   development = false;
bool                   announced_phy = false;
Subscriber             subscribers[kLogSubscribers];
ds5e::net::Datagram    datagram;  // 1.5 KB: here rather than on the call stack
uint32_t               next_report_us = 0;
uint32_t               reported_errors = 0;
uint32_t               reported_activity = 0;
bool                   pad_waiting = false;  // a pad control transfer runs for pad_requester
bool                   pad_request_in = false;
ds5e::Endpoint         pad_requester;
uint8_t                pad_reply[2 + auth_pad::kMaxControl];
uint16_t               link_port = 0;  // the input protocol's, 0 while it is off
uint32_t               link_unsent = 0;  // its datagrams the stack had no room for

uint32_t ip_of(const uint8_t a[4])
{
    return static_cast<uint32_t>(a[0]) << 24 | static_cast<uint32_t>(a[1]) << 16 | static_cast<uint32_t>(a[2]) << 8 | a[3];
}

// "a.b.c.d" in a caller's buffer of at least 16 bytes.
const char* dotted(char* out, uint32_t ip)
{
    snprintf(out, 16, "%lu.%lu.%lu.%lu", ip >> 24 & 0xFFul, ip >> 16 & 0xFFul, ip >> 8 & 0xFFul, ip & 0xFFul);
    return out;
}

void transmit_queued()
{
    while (uint8_t* buffer = enet::transmit_buffer()) {
        const size_t n = stack->poll_transmit(buffer, enet::kBufferSize);
        if (!n) return;
        enet::transmit(n);
    }
}

void subscribe(const ds5e::Endpoint& from, uint32_t now_us)
{
    Subscriber* slot = nullptr;
    for (Subscriber& s : subscribers) {
        if (s.active && s.to == from) slot = &s;
    }
    const bool renewal = slot != nullptr;
    for (Subscriber& s : subscribers) {
        if (!slot && !s.active) slot = &s;
    }
    if (!slot) {  // both taken: the one closer to its end makes room
        slot = &subscribers[0];
        for (Subscriber& s : subscribers) {
            if (static_cast<int32_t>(s.until_us - slot->until_us) < 0) slot = &s;
        }
    }
    slot->to = from;
    slot->until_us = now_us + kLogLeaseUs;
    slot->active = true;
    if (!renewal) {
        slot->next_line = console::oldest_number();
        char ip[16];
        console::log("log: %s:%u subscribed", dotted(ip, from.ip), from.port);
    }
}

void answer_pad(const ds5e::Endpoint& to, uint8_t kind, uint8_t status, const uint8_t* data, size_t length,
                uint32_t now_us)
{
    pad_reply[0] = kind;
    pad_reply[1] = status;
    if (length) memcpy(pad_reply + 2, data, length);
    stack->send_udp(kPadPort, to, pad_reply, 2 + length, now_us);
    transmit_queued();
}

void put32(uint8_t* p, uint32_t v)
{
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

void serve_pad(uint32_t now_us)
{
    const uint8_t* d = datagram.data;
    const size_t n = datagram.length;
    const uint8_t kind = n ? d[0] : '?';
    if (!auth_pad::present() && kind != '?' && strchr("ICDKOAM", kind)) {
        answer_pad(datagram.from, kind, kPadAbsent, nullptr, 0, now_us);
        return;
    }
    if (kind == 'I' && n == 1) {
        uint8_t body[8 + auth_pad::kInputSize];
        size_t length = 0;
        if (!auth_pad::latest_input(body + 8, length)) {
            answer_pad(datagram.from, kind, kPadNoReport, nullptr, 0, now_us);
            return;
        }
        put32(body, auth_pad::input_count());
        put32(body + 4, auth_pad::input_age_us());
        answer_pad(datagram.from, kind, kPadOk, body, 8 + length, now_us);
        return;
    }
    if (kind == 'C' && n >= 9) {
        auth_pad::Setup s;
        s.bmRequestType = d[1];
        s.bRequest = d[2];
        s.wValue = static_cast<uint16_t>(d[3] | d[4] << 8);
        s.wIndex = static_cast<uint16_t>(d[5] | d[6] << 8);
        s.wLength = static_cast<uint16_t>(d[7] | d[8] << 8);
        const bool in = (s.bmRequestType & 0x80) != 0;
        const size_t expected = 9 + (in ? 0 : static_cast<size_t>(s.wLength));
        if (s.wLength > auth_pad::kMaxControl || n != expected) {
            answer_pad(datagram.from, kind, kPadBadRequest, nullptr, 0, now_us);
        } else if (pad_waiting || !auth_pad::start_control(s, d + 9)) {
            answer_pad(datagram.from, kind, kPadBusy, nullptr, 0, now_us);
        } else {
            pad_waiting = true;
            pad_request_in = in;
            pad_requester = datagram.from;
        }
        return;
    }
    if (!ds5::kPassthroughOnly && (kind == 'D' || kind == 'K') && n == 1) {  // a relay fault on purpose, for tests
        ds5::inject_input(static_cast<char>(kind));
        answer_pad(datagram.from, kind, kPadOk, nullptr, 0, now_us);
        return;
    }
    if (!ds5::kPassthroughOnly && kind == 'O' && n == 5) {  // the left stick at x, y for a while
        ds5::overlay_stick(d[1], d[2], static_cast<uint16_t>(d[3] | d[4] << 8));
        answer_pad(datagram.from, kind, kPadOk, nullptr, 0, now_us);
        return;
    }
    if (kind == 'A' && n == 8) {  // a test tone on the pad's speaker stream: channels, Hz, amplitude, ms
        audio_relay::tone(d[1], static_cast<uint16_t>(d[2] | d[3] << 8), static_cast<uint16_t>(d[4] | d[5] << 8),
                          static_cast<uint16_t>(d[6] | d[7] << 8));
        answer_pad(datagram.from, kind, kPadOk, nullptr, 0, now_us);
        return;
    }
    if (kind == 'M' && n == 2 && d[1] <= 2) {  // how the speaker descriptors address the pad
        auth_pad::set_split_mode(static_cast<auth_pad::SplitMode>(d[1]));
        console::log("audio: pad descriptor mode set to %s", d[1] == 0 ? "auto" : d[1] == 1 ? "split" : "plain");
        answer_pad(datagram.from, kind, kPadOk, nullptr, 0, now_us);
        return;
    }
    answer_pad(datagram.from, kind, kPadBadRequest, nullptr, 0, now_us);
}

// Answers a pad control transfer once it ended.
void finish_pad(uint32_t now_us)
{
    if (!pad_waiting) return;
    const uint8_t* data = nullptr;
    uint16_t length = 0;
    const auth_pad::Status s = auth_pad::control_status(data, length);
    if (s == auth_pad::Status::Pending) return;
    pad_waiting = false;
    const bool ok = s == auth_pad::Status::Done;
    answer_pad(pad_requester, 'C', ok ? kPadOk : kPadFailed, data, ok && pad_request_in ? length : 0, now_us);
}

// The input protocol's datagrams, oldest first.
void send_link(uint32_t now_us)
{
    ds5e::Transmit t;
    while (host_link::poll_transmit(t)) {
        if (!stack->send_udp(link_port, t.to, t.data, t.length, now_us)) ++link_unsent;
        transmit_queued();
    }
}

void serve(uint32_t now_us)
{
    while (stack->poll_datagram(datagram)) {
        if (link_port && datagram.port == link_port) {
            host_link::handle(datagram.from, datagram.data, datagram.length, now_us);
            send_link(now_us);
        } else if (datagram.port == kEchoPort) {
            stack->send_udp(kEchoPort, datagram.from, datagram.data, datagram.length, now_us);
            transmit_queued();  // straight back: the echo measures the round trip
        } else if (datagram.port == kLogPort) {
            subscribe(datagram.from, now_us);
        } else if (datagram.port == kPadPort) {
            serve_pad(now_us);
        }
    }
}

void feed_log(uint32_t now_us)
{
    for (Subscriber& s : subscribers) {
        if (!s.active) continue;
        if (ds5e::time_reached(now_us, s.until_us)) {
            s.active = false;
            continue;
        }
        for (int i = 0; i < kLogLinesPerPoll; ++i) {
            if (static_cast<int32_t>(s.next_line - console::oldest_number()) < 0) s.next_line = console::oldest_number();
            const char* text;
            size_t length;
            if (!console::line(s.next_line, text, length)) break;
            if (stack->queued()) return;  // a line goes out only when nothing else waits
            if (!stack->send_udp(kLogPort, s.to, text, length, now_us)) break;
            ++s.next_line;
            transmit_queued();
        }
    }
}

void log_events()
{
    ds5e::net::Event e;
    while (stack->poll_event(e)) {
        char ip[16];
        if (e.kind == ds5e::net::EventKind::AddressConflict) {
            console::log("net: ADDRESS CONFLICT: %02x:%02x:%02x:%02x:%02x:%02x also uses %s", e.mac[0], e.mac[1],
                         e.mac[2], e.mac[3], e.mac[4], e.mac[5], dotted(ip, e.ip));
        } else {
            console::log("net: %s does not answer ARP", dotted(ip, e.ip));
        }
    }
}

// Wire faults show at once (the counters move once a second); traffic every ten seconds when there was any.
void report(uint32_t now_us)
{
    const enet::Counters c = enet::counters();
    const ds5e::net::Counters& s = stack->counters();
    const uint32_t errors = c.rx_crc + c.rx_align + c.rx_overflow + c.rx_fragments + c.rx_jabbers + c.phy_rx_errors +
                            c.phy_false_carriers + c.rx_dropped + c.tx_errors;
    if (errors != reported_errors) {
        reported_errors = errors;
        console::log("net: errors: crc %lu align %lu overflow %lu fragments %lu jabbers %lu, phy rx %lu false carrier "
                     "%lu, dropped %lu, tx %lu",
                     c.rx_crc, c.rx_align, c.rx_overflow, c.rx_fragments, c.rx_jabbers, c.phy_rx_errors,
                     c.phy_false_carriers, c.rx_dropped, c.tx_errors);
    }
    if (!ds5e::time_reached(now_us, next_report_us)) return;
    next_report_us = now_us + kReportIntervalUs;
    const uint32_t activity = s.frames_in + s.frames_out;
    if (activity == reported_activity) return;
    reported_activity = activity;
    console::log("net: mac rx %lu tx %lu; stack in %lu out %lu, arp %lu/%lu, echo %lu, udp in %lu out %lu, "
                 "dropped %lu/%lu/%lu/%lu/%lu/%lu",
                 c.rx_ok, c.tx_ok, s.frames_in, s.frames_out, s.arp_answered, s.arp_requests, s.icmp_echoes,
                 s.udp_in, s.udp_out, s.malformed, s.bad_checksum, s.fragments, s.unresolved, s.queue_full,
                 s.no_route);
}

}  // namespace

void begin(const ds5e::BoardSetup& setup, const uint8_t mac[6])
{
    if (!setup.set_up()) {
        console::log("net: not set up, Ethernet stays off");
        return;
    }
    ds5e::net::Config config;
    memcpy(config.mac, mac, sizeof config.mac);
    config.address = ip_of(setup.config.address);
    config.netmask = ip_of(setup.config.netmask);
    config.gateway = ip_of(setup.config.gateway);
    stack = new (stack_storage) Stack(config);
    development = setup.config.auth_mode == DS5E_AUTH_NONE;
    if (development) {
        stack->listen(kEchoPort);
        stack->listen(kLogPort);
        stack->listen(kPadPort);
    }
    enet::begin(mac);
    char ip[16];
    char mask[16];
    console::log("net: %s mask %s, MAC %02x:%02x:%02x:%02x:%02x:%02x%s", dotted(ip, config.address),
                 dotted(mask, config.netmask), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                 development ? ", development mode: echo on UDP 7, console on UDP 9556, pad on UDP 9557" : "");
}

void poll()
{
    if (!stack) return;
    const uint32_t now = micros();
    if (enet::poll(now)) {
        const enet::Link& l = enet::link();
        stack->set_link(l.up, now);
        if (l.up) {
            console::log("net: link up, %s Mbps %s duplex%s", l.speed_100 ? "100" : "10",
                         l.full_duplex ? "full" : "half", l.crossover ? ", crossover" : "");
        } else {
            console::log("net: link down");
        }
    }
    if (!announced_phy) {
        if (enet::state() == enet::State::NoPhy) {
            console::log("net: no Ethernet PHY answered (a Teensy 4.1 without Ethernet?)");
            stack = nullptr;
            return;
        }
        if (enet::state() == enet::State::Running) {
            announced_phy = true;
            console::log("net: PHY DP83825I rev %u", enet::phy_revision() & 0xF);
        }
    }

    for (int i = 0; i < kFramesPerPoll; ++i) {
        const uint8_t* frame;
        const size_t n = enet::receive(frame);
        if (!n) break;
        stack->handle_frame(frame, n, now);
        enet::release();
        serve(now);
        transmit_queued();
    }
    uint32_t deadline;
    if (stack->poll_timeout(deadline) && ds5e::time_reached(now, deadline)) stack->handle_timeout(now);
    if (link_port) {
        host_link::poll(now);
        send_link(now);
    }
    log_events();
    if (development) {
        finish_pad(now);
        feed_log(now);
    }
    transmit_queued();
    report(now);
}

void open_link(uint16_t port)
{
    if (!stack || !port) return;
    link_port = port;
    stack->listen(port);
}

}  // namespace network
