// Ethernet networking glue: W5500 MACRAW + ds5e::net::Stack + host_link + dev services. MIT License.
#include "network.h"

#include <ds5e/net.hpp>
#include <ds5e/protocol.h>
#include <new>
#include <stdio.h>
#include <string.h>

#include "auth_pad.h"
#include "console.h"
#include "ds5_mirror.h"
#include "host_link.h"
#include "pico/time.h"
#include "setup_mode.h"
#include "w5500.h"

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
Subscriber             subscribers[kLogSubscribers];
ds5e::net::Datagram    datagram;
uint32_t               next_report_us = 0;
uint32_t               reported_activity = 0;

bool           pad_waiting = false;
bool           pad_request_in = false;
ds5e::Endpoint pad_requester;
uint8_t        pad_reply[2 + auth_pad::kMaxControl];

uint16_t link_port = 0;
uint32_t link_unsent = 0;

uint32_t ip_of(const uint8_t a[4])
{
    return (static_cast<uint32_t>(a[0]) << 24) | (static_cast<uint32_t>(a[1]) << 16) |
           (static_cast<uint32_t>(a[2]) << 8) | a[3];
}

const char* dotted(char* out, uint32_t ip)
{
    snprintf(out, 16, "%lu.%lu.%lu.%lu",
             static_cast<unsigned long>((ip >> 24) & 0xFFu),
             static_cast<unsigned long>((ip >> 16) & 0xFFu),
             static_cast<unsigned long>((ip >> 8) & 0xFFu),
             static_cast<unsigned long>(ip & 0xFFu));
    return out;
}

void put32(uint8_t* p, uint32_t v)
{
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

void transmit_queued()
{
    while (uint8_t* buffer = w5500::transmit_buffer()) {
        const size_t n = stack->poll_transmit(buffer, w5500::kBufferSize);
        if (!n) return;
        w5500::transmit(n);
    }
}

void send_link(uint32_t now_us)
{
    if (!link_port) return;
    ds5e::Transmit t;
    while (host_link::poll_transmit(t)) {
        if (!stack->send_udp(link_port, t.to, t.data, t.length, now_us)) ++link_unsent;
        transmit_queued();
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
    if (!slot) {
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
        console::log("log: %s:%u subscribed", dotted(ip, from.ip), slot->to.port);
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

void serve_pad(uint32_t now_us)
{
    const uint8_t* d = datagram.data;
    const size_t   n = datagram.length;
    const uint8_t  kind = n ? d[0] : '?';

    if (kind == 'B') {
        answer_pad(datagram.from, 'B', kPadOk, nullptr, 0, now_us);
        ds5::request_reboot();
        setup_mode::request_bootloader();
        return;
    }

    if (kind == '?') {
        char buf[128];
        const int len = snprintf(buf, sizeof(buf), "present=%u vid=%04x pid=%04x if=%u in=%lu out=%lu",
                                 auth_pad::present() ? 1u : 0u,
                                 auth_pad::vid(),
                                 auth_pad::pid(),
                                 auth_pad::hid_interface(),
                                 static_cast<unsigned long>(auth_pad::input_count()),
                                 static_cast<unsigned long>(auth_pad::output_count()));
        answer_pad(datagram.from, '?', kPadOk, reinterpret_cast<const uint8_t*>(buf),
                   len > 0 ? static_cast<size_t>(len) : 0, now_us);
        return;
    }

    if (!auth_pad::present()) {
        answer_pad(datagram.from, kind, kPadAbsent, nullptr, 0, now_us);
        return;
    }

    if (kind == 'I' && n == 1) {
        uint8_t report[8 + auth_pad::kInputSize] = {};
        size_t  rlen = 0;
        if (!auth_pad::latest_input(report + 8, rlen)) {
            answer_pad(datagram.from, 'I', kPadNoReport, nullptr, 0, now_us);
            return;
        }
        put32(report, auth_pad::input_count());
        put32(report + 4, auth_pad::input_age_us());
        answer_pad(datagram.from, 'I', kPadOk, report, 8 + rlen, now_us);
        return;
    }

    if (!ds5::kPassthroughOnly && (kind == 'D' || kind == 'K') && n == 1) {
        ds5::inject_input(static_cast<char>(kind));
        answer_pad(datagram.from, kind, kPadOk, nullptr, 0, now_us);
        return;
    }

    if (!ds5::kPassthroughOnly && kind == 'O' && n == 5) {
        ds5::overlay_stick(d[1], d[2], static_cast<uint16_t>(d[3] | (static_cast<uint16_t>(d[4]) << 8)));
        answer_pad(datagram.from, 'O', kPadOk, nullptr, 0, now_us);
        return;
    }

    if (kind == 'C' && n >= 9) {
        if (pad_waiting || ds5::control_busy()) {
            answer_pad(datagram.from, 'C', kPadBusy, nullptr, 0, now_us);
            return;
        }
        auth_pad::Setup s = {};
        s.bmRequestType = d[1];
        s.bRequest = d[2];
        s.wValue = static_cast<uint16_t>(d[3] | (static_cast<uint16_t>(d[4]) << 8));
        s.wIndex = static_cast<uint16_t>(d[5] | (static_cast<uint16_t>(d[6]) << 8));
        s.wLength = static_cast<uint16_t>(d[7] | (static_cast<uint16_t>(d[8]) << 8));
        const bool in = (s.bmRequestType & 0x80u) != 0;
        if (s.wLength > auth_pad::kMaxControl || (!in && n != 9u + s.wLength) || (in && n != 9u)) {
            answer_pad(datagram.from, 'C', kPadBadRequest, nullptr, 0, now_us);
            return;
        }
        if (!auth_pad::start_control(s, in ? nullptr : d + 9)) {
            answer_pad(datagram.from, 'C', kPadBusy, nullptr, 0, now_us);
            return;
        }
        pad_waiting = true;
        pad_request_in = in;
        pad_requester = datagram.from;
        return;
    }

    answer_pad(datagram.from, kind, kPadBadRequest, nullptr, 0, now_us);
}

void finish_pad_control(uint32_t now_us)
{
    if (!pad_waiting) return;
    const uint8_t* data = nullptr;
    uint16_t       len = 0;
    const auto     st = auth_pad::control_status(data, len);
    if (st == auth_pad::Status::Pending) return;
    pad_waiting = false;
    if (st == auth_pad::Status::Done) {
        answer_pad(pad_requester, 'C', kPadOk, pad_request_in ? data : nullptr, pad_request_in ? len : 0, now_us);
    } else {
        answer_pad(pad_requester, 'C', kPadFailed, nullptr, 0, now_us);
    }
}

void serve(uint32_t now_us)
{
    while (stack->poll_datagram(datagram)) {
        if (link_port && datagram.port == link_port) {
            host_link::handle(datagram.from, datagram.data, datagram.length, now_us);
            send_link(now_us);
        } else if (development && datagram.port == kEchoPort) {
            stack->send_udp(kEchoPort, datagram.from, datagram.data, datagram.length, now_us);
            transmit_queued();
        } else if (development && datagram.port == kLogPort) {
            subscribe(datagram.from, now_us);
        } else if (development && datagram.port == kPadPort) {
            serve_pad(now_us);
        }
    }
}

void send_logs(uint32_t now_us)
{
    if (!development || !stack->link_up()) return;
    int sent = 0;
    for (Subscriber& s : subscribers) {
        if (!s.active) continue;
        if (static_cast<int32_t>(now_us - s.until_us) >= 0) {
            s.active = false;
            continue;
        }
        const uint32_t oldest = console::oldest_number();
        if (s.next_line < oldest) s.next_line = oldest;
        while (sent < kLogLinesPerPoll && stack->queued() == 0 && s.next_line < console::next_number()) {
            const char* text = nullptr;
            size_t      len = 0;
            if (!console::line(s.next_line, text, len)) break;
            if (!stack->send_udp(kLogPort, s.to, text, len, now_us)) break;
            transmit_queued();
            ++s.next_line;
            ++sent;
        }
    }
}

void log_link(const w5500::Link& l)
{
    if (l.up) {
        console::log("net: link up %s Mbps %s duplex", l.speed_100 ? "100" : "10", l.full_duplex ? "full" : "half");
    } else {
        console::log("net: link down");
    }
}

}  // namespace

void begin(const ds5e::BoardSetup& setup, const uint8_t mac[6])
{
    if (!setup.set_up()) {
        console::log("net: not set up, Ethernet stays off");
        return;
    }

    ds5e::net::Config cfg = {};
    memcpy(cfg.mac, mac, sizeof(cfg.mac));
    cfg.address = ip_of(setup.config.address);
    cfg.netmask = ip_of(setup.config.netmask);
    cfg.gateway = ip_of(setup.config.gateway);

    stack = new (stack_storage) Stack(cfg);
    development = setup.config.auth_mode == DS5E_AUTH_NONE;
    if (development) {
        stack->listen(kEchoPort);
        stack->listen(kLogPort);
        stack->listen(kPadPort);
    }

    w5500::begin(mac);
    if (w5500::state() != w5500::State::Running) {
        console::log("net: W5500 not found (VERSIONR=0x%02x)", w5500::chip_version());
        stack = nullptr;
        return;
    }

    char ip_str[16], mask_str[16], gw_str[16];
    console::log("net: W5500 v0x%02x MACRAW %s/%s gw %s mac %02x:%02x:%02x:%02x:%02x:%02x%s",
                 w5500::chip_version(),
                 dotted(ip_str, cfg.address),
                 dotted(mask_str, cfg.netmask),
                 dotted(gw_str, cfg.gateway),
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                 development ? " (dev: echo 7, log 9556, pad 9557)" : "");

    const uint32_t now_us = time_us_32();
    if (w5500::link().up) {
        log_link(w5500::link());
        stack->set_link(true, now_us);
        transmit_queued();
    }
    next_report_us = now_us + kReportIntervalUs;
}

void open_link(uint16_t port)
{
    if (!stack || !port) return;
    link_port = port;
    stack->listen(port);
}

void poll()
{
    if (!stack) return;
    const uint32_t now_us = time_us_32();

    if (w5500::poll(now_us)) {
        const w5500::Link& l = w5500::link();
        log_link(l);
        stack->set_link(l.up, now_us);
        transmit_queued();
    }

    for (int i = 0; i < kFramesPerPoll; ++i) {
        const uint8_t* frame = nullptr;
        const size_t   len = w5500::receive(frame);
        if (!len) break;
        stack->handle_frame(frame, len, now_us);
        w5500::release();
        serve(now_us);
        transmit_queued();
    }

    uint32_t deadline_us = 0;
    if (stack->poll_timeout(deadline_us) && ds5e::time_reached(now_us, deadline_us)) {
        stack->handle_timeout(now_us);
        transmit_queued();
    }

    if (link_port) {
        host_link::poll(now_us);
        send_link(now_us);
    }

    if (development) {
        finish_pad_control(now_us);
        send_logs(now_us);
    }

    ds5e::net::Event ev;
    while (stack->poll_event(ev)) {
        char ip_str[16];
        if (ev.kind == ds5e::net::EventKind::AddressConflict) {
            console::log("net: address conflict %s with %02x:%02x:%02x:%02x:%02x:%02x",
                         dotted(ip_str, ev.ip),
                         ev.mac[0], ev.mac[1], ev.mac[2], ev.mac[3], ev.mac[4], ev.mac[5]);
        } else {
            console::log("net: %s did not answer ARP", dotted(ip_str, ev.ip));
        }
    }

    if (static_cast<int32_t>(now_us - next_report_us) >= 0) {
        next_report_us = now_us + kReportIntervalUs;
        const ds5e::net::Counters& c = stack->counters();
        const w5500::Counters      wc = w5500::counters();
        const uint32_t             activity = c.arp_answered + c.icmp_echoes + c.udp_in;
        if (activity != reported_activity) {
            reported_activity = activity;
            console::log("net: rx=%lu tx=%lu arp=%lu icmp=%lu udp_in=%lu udp_out=%lu drop=%lu/%lu qfull=%lu",
                         static_cast<unsigned long>(wc.rx_ok),
                         static_cast<unsigned long>(wc.tx_ok),
                         static_cast<unsigned long>(c.arp_answered),
                         static_cast<unsigned long>(c.icmp_echoes),
                         static_cast<unsigned long>(c.udp_in),
                         static_cast<unsigned long>(c.udp_out),
                         static_cast<unsigned long>(wc.rx_dropped),
                         static_cast<unsigned long>(wc.tx_dropped),
                         static_cast<unsigned long>(c.queue_full));
        }
    }
}

}  // namespace network
