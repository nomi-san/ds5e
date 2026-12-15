// Dynamic DualSense Full-Speed transparent proxy on native RP2350 USB device. MIT License.
#include "ds5_mirror.h"

#include <string.h>

#include "auth_pad.h"
#include "console.h"
#include "hardware/irq.h"
#include "pico/time.h"
#include "usb_device.h"

namespace ds5 {
namespace {

constexpr uint16_t kSonyVid = 0x054Cu;
constexpr uint16_t kDs5Pid = 0x0CE6u;
constexpr uint16_t kDs5EdgePid = 0x0DF2u;

// Debug request a console never sends: GET_DESCRIPTOR type 0xDB, wIndex 0x5E45 -> enter BOOTSEL.
constexpr uint8_t  kDebugDescriptorType = 0xDBu;
constexpr uint16_t kRebootMagic = 0x5E45u;

constexpr uint8_t  kSpeakerInterface = 1;
constexpr uint8_t  kMicInterface = 2;
constexpr uint16_t kMicSilenceBytes = 192;  // 48 kHz x 2 ch x 16-bit

// Cached descriptors fetched live from the attached DualSense.
struct DescriptorCache {
    bool     ready = false;
    uint32_t claim = 0;

    uint8_t  dev[18] = {};
    uint16_t dev_len = 0;

    uint8_t  cfg[512] = {};
    uint16_t cfg_len = 0;

    uint8_t  qual[10] = {};
    uint16_t qual_len = 0;

    uint8_t  other_cfg[512] = {};
    uint16_t other_cfg_len = 0;

    uint8_t  str0[16] = {};
    uint16_t str0_len = 0;
    uint8_t  str1[128] = {};
    uint16_t str1_len = 0;
    uint8_t  str2[128] = {};
    uint16_t str2_len = 0;
    uint8_t  str3[128] = {};
    uint16_t str3_len = 0;

    uint8_t  hid_desc[16] = {};
    uint16_t hid_desc_len = 0;
    uint16_t hid_rdesc_expected = 0;

    uint8_t  rdesc[512] = {};
    uint16_t rdesc_len = 0;

    // Parsed endpoints from the pad's Full-Speed configuration descriptor.
    uint8_t  hid_if = 3;
    uint8_t  ep_speaker = 1;
    uint16_t mps_speaker = 392;
    uint8_t  ep_mic = 2;
    uint16_t mps_mic = 196;
    uint8_t  ep_out = 3;
    uint16_t mps_out = 64;
    uint8_t  ep_in = 4;
    uint16_t mps_in = 64;
};

enum class FetchStep : uint8_t {
    Idle,
    Dev,
    CfgHdr,
    CfgFull,
    Qual,
    OtherHdr,
    OtherFull,
    Str0,
    Str1,
    Str2,
    Str3,
    HidReport,
    Done,
};

DescriptorCache desc = {};
FetchStep       fetch_step = FetchStep::Idle;
bool            fetch_in_flight = false;
uint16_t        fetch_len = 0;

// Deferred EP0 control forwarding state: `fwd` is written by USBCTRL_IRQ; `run` is owned by poll().
struct ForwardCtrl {
    volatile bool waiting = false;
    uint32_t      token = 0;
    usbdev::Setup setup = {};
    uint8_t       out_buf[usbdev::kMaxControl] = {};
    uint16_t      out_len = 0;
    uint32_t      started_us = 0;
};

struct ActiveCtrl {
    bool          running = false;
    uint32_t      token = 0;
    usbdev::Setup setup = {};
    uint8_t       out_buf[usbdev::kMaxControl] = {};
    uint16_t      out_len = 0;
    uint32_t      started_us = 0;
};

ForwardCtrl fwd = {};
ActiveCtrl  run = {};

class UsbIrqLock {
public:
    UsbIrqLock() : enabled_(irq_is_enabled(USBCTRL_IRQ))
    {
        if (enabled_) irq_set_enabled(USBCTRL_IRQ, false);
    }
    ~UsbIrqLock()
    {
        if (enabled_) irq_set_enabled(USBCTRL_IRQ, true);
    }

private:
    bool enabled_;
};

// Output report ring buffer (EP 0x03 OUT IRQ -> main loop -> auth_pad::send_output).
constexpr size_t kOutQueueSize = 8;
struct OutItem {
    uint8_t data[auth_pad::kInputSize];
    uint8_t len;
};
OutItem          out_q[kOutQueueSize];
volatile uint8_t out_head = 0;
volatile uint8_t out_tail = 0;

// Runtime counters & timing.
volatile bool     want_reboot = false;
volatile uint32_t reboot_us = 0;
volatile uint32_t in_sent = 0;
volatile uint32_t in_skips = 0;
volatile uint32_t out_rx = 0;
volatile uint32_t out_dropped = 0;
volatile uint32_t spk_packets = 0;
volatile uint32_t mic_packets = 0;
volatile uint32_t ctrl_forwarded = 0;
volatile uint32_t ctrl_failed = 0;
volatile uint32_t last_in_done_us = 0;
volatile uint32_t poll_us_x16 = 0;

uint32_t last_pad_input_count = 0;
uint8_t  mic_silence[kMicSilenceBytes] = {};
uint32_t next_stats_us = 0;
bool     attached_to_host = false;

void parse_config_endpoints()
{
    const uint8_t* c = desc.cfg;
    const size_t   n = desc.cfg_len;
    uint8_t        cur_if = 0xFF;
    uint8_t        cur_cls = 0;

    for (size_t i = 0; i + 2 <= n && c[i] >= 2; i += c[i]) {
        const uint8_t len = c[i];
        const uint8_t type = c[i + 1];
        if (i + len > n) break;

        if (type == 0x04 && len >= 9) {  // Interface
            cur_if = c[i + 2];
            cur_cls = c[i + 5];
            if (cur_cls == 0x03) {
                desc.hid_if = cur_if;
            }
        } else if (type == 0x21 && cur_cls == 0x03 && len >= 9 && len <= sizeof(desc.hid_desc)) {  // HID
            memcpy(desc.hid_desc, c + i, len);
            desc.hid_desc_len = len;
            desc.hid_rdesc_expected = static_cast<uint16_t>(c[i + 7] | (static_cast<uint16_t>(c[i + 8]) << 8));
        } else if (type == 0x05 && len >= 7) {  // Endpoint
            const uint8_t  addr = c[i + 2];
            const uint8_t  ep_num = addr & 0x0Fu;
            const bool     is_in = (addr & 0x80u) != 0;
            const uint8_t  xfer = c[i + 3] & 0x03u;
            const uint16_t mps = static_cast<uint16_t>(c[i + 4] | (static_cast<uint16_t>(c[i + 5]) << 8));

            if (cur_cls == 0x03 && xfer == 3) {
                if (is_in) {
                    desc.ep_in = ep_num;
                    desc.mps_in = mps > auth_pad::kInputSize ? auth_pad::kInputSize : mps;
                } else {
                    desc.ep_out = ep_num;
                    desc.mps_out = mps > auth_pad::kInputSize ? auth_pad::kInputSize : mps;
                }
            } else if (cur_cls == 0x01 && xfer == 1) {
                if (cur_if == kSpeakerInterface && !is_in) {
                    desc.ep_speaker = ep_num;
                    desc.mps_speaker = mps;
                } else if (cur_if == kMicInterface && is_in) {
                    desc.ep_mic = ep_num;
                    desc.mps_mic = mps;
                }
            }
        }
    }
}

void feed_input_report()
{
    if (usbdev::configuration() == 0 || usbdev::in_busy(desc.ep_in)) return;
    uint8_t  rep[auth_pad::kInputSize];
    size_t   len = 0;
    uint32_t skipped = 0;
    if (auth_pad::newer_input(last_pad_input_count, rep, len, skipped)) {
        if (skipped) in_skips = in_skips + skipped;
        if (usbdev::transmit(desc.ep_in, rep, static_cast<uint16_t>(len))) {
            in_sent = in_sent + 1u;
        }
    }
}

//--------------------------------------------------------------------
// USB device callbacks (called inside USBCTRL_IRQ on Core 0)
//--------------------------------------------------------------------

void on_in_done(uint8_t ep)
{
    if (ep == desc.ep_in) {
        const uint32_t now = time_us_32();
        if (last_in_done_us != 0) {
            const uint32_t dt = static_cast<uint32_t>(now - last_in_done_us);
            if (dt < 100'000u) {
                const uint32_t avg = poll_us_x16;
                poll_us_x16 = avg ? static_cast<uint32_t>(avg + (static_cast<int32_t>(dt * 16u - avg) / 16))
                                  : (dt * 16u);
            }
        }
        last_in_done_us = now;
        feed_input_report();
    } else if (ep == desc.ep_mic) {
        mic_packets = mic_packets + 1u;
        usbdev::transmit(desc.ep_mic, mic_silence, kMicSilenceBytes);
    }
}

void on_out_done(uint8_t ep, const uint8_t* data, uint16_t len)
{
    if (ep == desc.ep_out) {
        out_rx = out_rx + 1u;
        const uint8_t next = static_cast<uint8_t>((out_head + 1u) % kOutQueueSize);
        if (next == out_tail) {
            out_dropped = out_dropped + 1u;
        } else {
            const uint16_t n = (len > auth_pad::kInputSize) ? auth_pad::kInputSize : len;
            memcpy(out_q[out_head].data, data, n);
            out_q[out_head].len = static_cast<uint8_t>(n);
            out_head = next;
        }
        usbdev::receive(desc.ep_out, desc.mps_out);
    } else if (ep == desc.ep_speaker) {
        spk_packets = spk_packets + 1u;
        usbdev::receive(desc.ep_speaker, desc.mps_speaker);
    }
}

void on_configured(uint8_t cfg)
{
    if (cfg == 0) return;
    usbdev::configure_out(desc.ep_speaker, usbdev::Type::Isochronous, desc.mps_speaker, on_out_done);
    usbdev::configure_in(desc.ep_mic, usbdev::Type::Isochronous, desc.mps_mic, on_in_done);
    usbdev::configure_out(desc.ep_out, usbdev::Type::Interrupt, desc.mps_out, on_out_done);
    usbdev::configure_in(desc.ep_in, usbdev::Type::Interrupt, desc.mps_in, on_in_done);

    last_pad_input_count = auth_pad::input_count();
    last_in_done_us = 0;
    poll_us_x16 = 0;
    usbdev::receive(desc.ep_out, desc.mps_out);
    feed_input_report();
}

void on_alternate(uint8_t itf, uint8_t alt)
{
    if (itf == kSpeakerInterface) {
        usbdev::flush_out(desc.ep_speaker);
        if (alt == 1) {
            usbdev::receive(desc.ep_speaker, desc.mps_speaker);
        }
    } else if (itf == kMicInterface) {
        usbdev::flush_in(desc.ep_mic);
        if (alt == 1) {
            usbdev::transmit(desc.ep_mic, mic_silence, kMicSilenceBytes);
        }
    }
}

bool reply_descriptor(const usbdev::Setup& s, usbdev::ControlReply& r)
{
    if (s.bRequest != 0x06u || (s.bmRequestType != 0x80u && s.bmRequestType != 0x81u)) return false;
    const uint8_t type = static_cast<uint8_t>(s.wValue >> 8);
    const uint8_t idx = static_cast<uint8_t>(s.wValue & 0xFFu);

    auto send = [&](const uint8_t* ptr, uint16_t len) -> bool {
        if (!ptr || len == 0) return false;
        r.kind = usbdev::ControlReply::In;
        r.data = ptr;
        r.length = len;
        return true;
    };

    switch (type) {
    case 0x01u: return send(desc.dev, desc.dev_len);
    case 0x02u: return send(desc.cfg, desc.cfg_len);
    case 0x06u: return send(desc.qual, desc.qual_len);
    case 0x07u: return send(desc.other_cfg, desc.other_cfg_len);
    case 0x03u:
        if (idx == 0) return send(desc.str0, desc.str0_len);
        if (idx == desc.dev[14]) return send(desc.str1, desc.str1_len);
        if (idx == desc.dev[15]) return send(desc.str2, desc.str2_len);
        if (idx != 0 && idx == desc.dev[16]) return send(desc.str3, desc.str3_len);
        return false;
    case 0x21u:
        if ((s.wIndex & 0xFFu) != desc.hid_if) return false;
        return send(desc.hid_desc, desc.hid_desc_len);
    case 0x22u:
        if ((s.wIndex & 0xFFu) != desc.hid_if) return false;
        return send(desc.rdesc, desc.rdesc_len);
    case kDebugDescriptorType:
        if (s.wIndex != kRebootMagic) return false;
        {
            static const uint8_t ack[2] = {2, kDebugDescriptorType};
            want_reboot = true;
            reboot_us = time_us_32();
            return send(ack, sizeof(ack));
        }
    default:
        return false;
    }
}

bool queue_forward(const usbdev::Setup& s, usbdev::ControlReply& r)
{
    if (!auth_pad::present() || s.wLength > auth_pad::kMaxControl) return false;
    fwd.setup = s;
    fwd.token = usbdev::control_token();
    fwd.out_len = 0;
    fwd.started_us = time_us_32();

    const bool dir_in = (s.bmRequestType & 0x80u) != 0;
    if (!dir_in && s.wLength > 0) {
        r.kind = usbdev::ControlReply::Out;
        r.length = s.wLength;
        r.defer_status = true;
    } else {
        r.kind = usbdev::ControlReply::Defer;
        fwd.waiting = true;
    }
    return true;
}

void on_control(const usbdev::Setup& s, usbdev::ControlReply& r)
{
    if (reply_descriptor(s, r)) return;

    // Forward all HID (IF 3) and Audio (IF 0..2 or Audio EP) class requests verbatim to the pad.
    const uint8_t req_type = s.bmRequestType & 0x60u;
    const uint8_t recip = s.bmRequestType & 0x1Fu;
    if (req_type == 0x20u && (recip == 0x01u || recip == 0x02u)) {
        if (queue_forward(s, r)) return;
    }

    r.kind = usbdev::ControlReply::Stall;
}

void on_control_out(const usbdev::Setup& s, const uint8_t* data, uint16_t length)
{
    if (fwd.token != usbdev::control_token() || fwd.setup.bmRequestType != s.bmRequestType ||
        fwd.setup.bRequest != s.bRequest || fwd.setup.wValue != s.wValue || fwd.setup.wIndex != s.wIndex) {
        return;
    }
    const uint16_t n = (length > sizeof(fwd.out_buf)) ? static_cast<uint16_t>(sizeof(fwd.out_buf)) : length;
    if (n > 0 && data != nullptr) {
        memcpy(fwd.out_buf, data, n);
    }
    fwd.out_len = n;
    fwd.waiting = true;
}

//--------------------------------------------------------------------
// Live descriptor fetcher (Core 0 main loop, before USB device attach)
//--------------------------------------------------------------------

void start_fetch_request(uint8_t bm, uint8_t req, uint16_t val, uint16_t idx, uint16_t len)
{
    auth_pad::Setup s = {bm, req, val, idx, len};
    fetch_len = len;
    if (auth_pad::start_control(s, nullptr)) {
        fetch_in_flight = true;
    }
}

void begin_descriptor_fetch()
{
    desc = {};
    desc.claim = auth_pad::claims();
    fetch_step = FetchStep::Dev;
    fetch_in_flight = false;
    console::log("mirror: fetching descriptors from %04x:%04x...", auth_pad::vid(), auth_pad::pid());
}

void poll_descriptor_fetch()
{
    if (fetch_step == FetchStep::Idle || fetch_step == FetchStep::Done) return;

    if (!fetch_in_flight) {
        switch (fetch_step) {
        case FetchStep::Dev:       start_fetch_request(0x80, 0x06, 0x0100, 0, 18); break;
        case FetchStep::CfgHdr:    start_fetch_request(0x80, 0x06, 0x0200, 0, 9); break;
        case FetchStep::CfgFull:   start_fetch_request(0x80, 0x06, 0x0200, 0, desc.cfg_len); break;
        case FetchStep::Qual:      start_fetch_request(0x80, 0x06, 0x0600, 0, 10); break;
        case FetchStep::OtherHdr:  start_fetch_request(0x80, 0x06, 0x0700, 0, 9); break;
        case FetchStep::OtherFull: start_fetch_request(0x80, 0x06, 0x0700, 0, desc.other_cfg_len); break;
        case FetchStep::Str0:      start_fetch_request(0x80, 0x06, 0x0300, 0, sizeof(desc.str0)); break;
        case FetchStep::Str1:
            if (desc.dev[14]) {
                const uint16_t lang = static_cast<uint16_t>(desc.str0[2] | (static_cast<uint16_t>(desc.str0[3]) << 8));
                start_fetch_request(0x80, 0x06, static_cast<uint16_t>(0x0300u | desc.dev[14]), lang, sizeof(desc.str1));
            } else {
                fetch_step = FetchStep::Str2;
            }
            break;
        case FetchStep::Str2:
            if (desc.dev[15]) {
                const uint16_t lang = static_cast<uint16_t>(desc.str0[2] | (static_cast<uint16_t>(desc.str0[3]) << 8));
                start_fetch_request(0x80, 0x06, static_cast<uint16_t>(0x0300u | desc.dev[15]), lang, sizeof(desc.str2));
            } else {
                fetch_step = FetchStep::Str3;
            }
            break;
        case FetchStep::Str3:
            if (desc.dev[16]) {
                const uint16_t lang = static_cast<uint16_t>(desc.str0[2] | (static_cast<uint16_t>(desc.str0[3]) << 8));
                start_fetch_request(0x80, 0x06, static_cast<uint16_t>(0x0300u | desc.dev[16]), lang, sizeof(desc.str3));
            } else {
                fetch_step = FetchStep::HidReport;
            }
            break;
        case FetchStep::HidReport: {
            const uint16_t rlen = (desc.hid_rdesc_expected && desc.hid_rdesc_expected <= sizeof(desc.rdesc))
                                      ? desc.hid_rdesc_expected
                                      : static_cast<uint16_t>(sizeof(desc.rdesc));
            start_fetch_request(0x81, 0x06, 0x2200, desc.hid_if, rlen);
            break;
        }
        default:
            break;
        }
        return;
    }

    const uint8_t* data = nullptr;
    uint16_t       len = 0;
    const auto     st = auth_pad::control_status(data, len);
    if (st == auth_pad::Status::Pending) return;
    fetch_in_flight = false;

    const bool ok = (st == auth_pad::Status::Done && len > 0);
    switch (fetch_step) {
    case FetchStep::Dev:
        if (!ok || len < 18) { fetch_step = FetchStep::Idle; console::log("mirror: dev desc failed"); return; }
        memcpy(desc.dev, data, 18);
        desc.dev_len = 18;
        fetch_step = FetchStep::CfgHdr;
        break;
    case FetchStep::CfgHdr: {
        if (!ok || len < 4) { fetch_step = FetchStep::Idle; console::log("mirror: cfg hdr failed"); return; }
        const uint16_t tot = static_cast<uint16_t>(data[2] | (static_cast<uint16_t>(data[3]) << 8));
        if (tot < 9 || tot > sizeof(desc.cfg)) { fetch_step = FetchStep::Idle; console::log("mirror: bad cfg len %u", tot); return; }
        desc.cfg_len = tot;
        fetch_step = FetchStep::CfgFull;
        break;
    }
    case FetchStep::CfgFull:
        if (!ok || len < 9) { fetch_step = FetchStep::Idle; console::log("mirror: cfg full failed"); return; }
        memcpy(desc.cfg, data, len);
        desc.cfg_len = len;
        parse_config_endpoints();
        fetch_step = FetchStep::Qual;
        break;
    case FetchStep::Qual:
        if (ok && len <= sizeof(desc.qual)) {
            memcpy(desc.qual, data, len);
            desc.qual_len = len;
        }
        fetch_step = FetchStep::OtherHdr;
        break;
    case FetchStep::OtherHdr:
        if (ok && len >= 4) {
            const uint16_t tot = static_cast<uint16_t>(data[2] | (static_cast<uint16_t>(data[3]) << 8));
            if (tot >= 9 && tot <= sizeof(desc.other_cfg)) {
                desc.other_cfg_len = tot;
                fetch_step = FetchStep::OtherFull;
                break;
            }
        }
        desc.other_cfg_len = 0;
        fetch_step = FetchStep::Str0;
        break;
    case FetchStep::OtherFull:
        if (ok && len <= sizeof(desc.other_cfg)) {
            memcpy(desc.other_cfg, data, len);
            desc.other_cfg_len = len;
        } else {
            desc.other_cfg_len = 0;
        }
        fetch_step = FetchStep::Str0;
        break;
    case FetchStep::Str0:
        if (ok && len >= 4 && len <= sizeof(desc.str0)) {
            memcpy(desc.str0, data, len);
            desc.str0_len = len;
        } else {
            desc.str0[0] = 4; desc.str0[1] = 3; desc.str0[2] = 0x09; desc.str0[3] = 0x04;
            desc.str0_len = 4;
        }
        fetch_step = FetchStep::Str1;
        break;
    case FetchStep::Str1:
        if (ok && len <= sizeof(desc.str1)) { memcpy(desc.str1, data, len); desc.str1_len = len; }
        fetch_step = FetchStep::Str2;
        break;
    case FetchStep::Str2:
        if (ok && len <= sizeof(desc.str2)) { memcpy(desc.str2, data, len); desc.str2_len = len; }
        fetch_step = FetchStep::Str3;
        break;
    case FetchStep::Str3:
        if (ok && len <= sizeof(desc.str3)) { memcpy(desc.str3, data, len); desc.str3_len = len; }
        fetch_step = FetchStep::HidReport;
        break;
    case FetchStep::HidReport:
        if (!ok || len > sizeof(desc.rdesc)) { fetch_step = FetchStep::Idle; console::log("mirror: rdesc failed"); return; }
        memcpy(desc.rdesc, data, len);
        desc.rdesc_len = len;
        desc.ready = true;
        fetch_step = FetchStep::Done;
        console::log("mirror: ready cfg=%uB rdesc=%uB hid_if=%u in=0x%02x out=0x%02x spk=0x%02x/%u mic=0x%02x/%u -> attach",
                     desc.cfg_len, desc.rdesc_len, desc.hid_if,
                     desc.ep_in | 0x80u, desc.ep_out,
                     desc.ep_speaker, desc.mps_speaker,
                     desc.ep_mic | 0x80u, desc.mps_mic);
        usbdev::attach();
        attached_to_host = true;
        break;
    default:
        break;
    }
}

void log_forwarded_ctrl(const ActiveCtrl& ac, bool ok, const uint8_t* data, uint16_t len, uint32_t dt_us)
{
    const usbdev::Setup& s = ac.setup;
    const uint8_t ifn = static_cast<uint8_t>(s.wIndex & 0xFFu);
    const uint8_t rtype = static_cast<uint8_t>(s.wValue >> 8);
    const uint8_t rid = static_cast<uint8_t>(s.wValue & 0xFFu);
    const bool    is_in = (s.bmRequestType & 0x80u) != 0;

    if (ifn == desc.hid_if && (s.bRequest == 0x01u || s.bRequest == 0x09u)) {
        // Log HID GET_REPORT / SET_REPORT (especially auth F0/F1/F2/F4/F5 and calibration/pairing).
        if (is_in && ok && rid == 0xF2u && len >= 3 && data != nullptr) {
            console::log("ctrl: GET F2 -> %uB [f2 %02x %02x] (%lu us)",
                         len, data[1], data[2], static_cast<unsigned long>(dt_us));
        } else if (is_in) {
            console::log("ctrl: GET %u:%02x req=%u -> %s %uB (%lu us)",
                         rtype, rid, s.wLength, ok ? "ok" : "STALL", len, static_cast<unsigned long>(dt_us));
        } else {
            const uint8_t b1 = (ac.out_len >= 2) ? ac.out_buf[1] : 0;
            const uint8_t b2 = (ac.out_len >= 3) ? ac.out_buf[2] : 0;
            console::log("ctrl: SET %u:%02x %uB [%02x %02x] -> %s (%lu us)",
                         rtype, rid, ac.out_len, b1, b2, ok ? "ok" : "STALL", static_cast<unsigned long>(dt_us));
        }
    } else {
        console::log("ctrl: bm=%02x b=%02x v=%04x i=%04x l=%u -> %s %uB (%lu us)",
                     s.bmRequestType, s.bRequest, s.wValue, s.wIndex, s.wLength,
                     ok ? "ok" : "STALL", len, static_cast<unsigned long>(dt_us));
    }
}

void poll_forwarded_ctrl()
{
    if (run.running) {
        const uint8_t* data = nullptr;
        uint16_t       len = 0;
        const auto     st = auth_pad::control_status(data, len);
        if (st == auth_pad::Status::Pending) return;
        run.running = false;

        const uint32_t dt_us = static_cast<uint32_t>(time_us_32() - run.started_us);
        const bool     is_in = (run.setup.bmRequestType & 0x80u) != 0;
        if (st == auth_pad::Status::Done) {
            ctrl_forwarded = ctrl_forwarded + 1u;
            if (is_in) usbdev::complete_in(run.token, data, len);
            else usbdev::complete_status(run.token);
            log_forwarded_ctrl(run, true, data, len, dt_us);
        } else {
            ctrl_failed = ctrl_failed + 1u;
            usbdev::stall_control(run.token);
            log_forwarded_ctrl(run, false, nullptr, 0, dt_us);
        }
        return;
    }

    bool have_req = false;
    {
        UsbIrqLock lock;
        if (fwd.waiting) {
            fwd.waiting = false;
            if (fwd.token == usbdev::control_token()) {
                run.token = fwd.token;
                run.setup = fwd.setup;
                run.out_len = fwd.out_len;
                run.started_us = fwd.started_us;
                if (run.out_len > 0) memcpy(run.out_buf, fwd.out_buf, run.out_len);
                have_req = true;
            }
        }
    }

    if (have_req) {
        const bool      is_in = (run.setup.bmRequestType & 0x80u) != 0;
        auth_pad::Setup ps = {
            run.setup.bmRequestType,
            run.setup.bRequest,
            run.setup.wValue,
            run.setup.wIndex,
            is_in ? run.setup.wLength : run.out_len,
        };
        if (auth_pad::start_control(ps, is_in ? nullptr : run.out_buf)) {
            run.running = true;
        } else {
            ctrl_failed = ctrl_failed + 1u;
            usbdev::stall_control(run.token);
        }
    }
}

void drain_usb_events()
{
    usbdev::Event ev;
    while (usbdev::pop_event(ev)) {
        switch (ev.kind) {
        case usbdev::EvReset:      console::log("usb: reset"); break;
        case usbdev::EvAddress:    console::log("usb: address %u", ev.a); break;
        case usbdev::EvConfigured: console::log("usb: configured %u", ev.a); break;
        case usbdev::EvAlternate:  console::log("usb: if %u alt %u", ev.a, ev.b); break;
        case usbdev::EvSuspend:    console::log("usb: suspend"); break;
        case usbdev::EvResume:     console::log("usb: resume"); break;
        case usbdev::EvStall:
            console::log("usb: stall bm=%02x b=%02lx v=%04x i=%04lx",
                         ev.a, static_cast<unsigned long>(ev.c & 0xFFu),
                         ev.b, static_cast<unsigned long>((ev.c >> 8) & 0xFFFFu));
            break;
        default:
            break;
        }
    }
}

}  // namespace

void begin()
{
    const usbdev::Callbacks cbs = {
        on_control,
        on_control_out,
        on_configured,
        on_alternate,
    };
    usbdev::begin(cbs);
    next_stats_us = time_us_32() + 10'000'000u;
    console::log("mirror: waiting for DualSense on PIO-USB host...");
}

void poll()
{
    drain_usb_events();

    const bool pad_ok = auth_pad::present() &&
                        auth_pad::vid() == kSonyVid &&
                        (auth_pad::pid() == kDs5Pid || auth_pad::pid() == kDs5EdgePid);

    if (!pad_ok) {
        if (attached_to_host) {
            console::log("mirror: pad gone -> detaching USB device");
            usbdev::detach();
            attached_to_host = false;
        }
        desc.ready = false;
        fetch_step = FetchStep::Idle;
        fetch_in_flight = false;
        {
            UsbIrqLock lock;
            fwd.waiting = false;
        }
        run.running = false;
        return;
    }

    if (!desc.ready || desc.claim != auth_pad::claims()) {
        if (attached_to_host) {
            usbdev::detach();
            attached_to_host = false;
        }
        if (fetch_step == FetchStep::Idle || desc.claim != auth_pad::claims()) {
            begin_descriptor_fetch();
        }
        poll_descriptor_fetch();
        return;
    }

    poll_forwarded_ctrl();
    {
        UsbIrqLock lock;
        feed_input_report();
    }

    // Forward queued HID interrupt OUT reports (rumble/LED/triggers) to the real pad.
    if (out_tail != out_head) {
        const OutItem& item = out_q[out_tail];
        if (auth_pad::send_output(item.data, item.len)) {
            out_tail = static_cast<uint8_t>((out_tail + 1u) % kOutQueueSize);
        }
    }

    const uint32_t now_us = time_us_32();
    if (static_cast<int32_t>(now_us - next_stats_us) >= 0) {
        next_stats_us = now_us + 10'000'000u;
        console::log("mirror: cfg=%u in=%lu skips=%lu poll=%luus out=%lu spk=%lu mic=%lu ctrl=%lu/%lu",
                     usbdev::configuration(),
                     static_cast<unsigned long>(in_sent),
                     static_cast<unsigned long>(in_skips),
                     static_cast<unsigned long>(poll_us_x16 / 16u),
                     static_cast<unsigned long>(out_rx),
                     static_cast<unsigned long>(spk_packets),
                     static_cast<unsigned long>(mic_packets),
                     static_cast<unsigned long>(ctrl_forwarded),
                     static_cast<unsigned long>(ctrl_failed));
    }
}

bool reboot_requested()
{
    if (!want_reboot) return false;
    // Allow 25 ms for the 2-byte 0xDB ACK status stage to finish cleanly before detaching.
    return static_cast<uint32_t>(time_us_32() - reboot_us) >= 25'000u;
}

void request_reboot()
{
    want_reboot = true;
    reboot_us = time_us_32();
}

bool control_busy()
{
    return fetch_in_flight || fwd.waiting || run.running;
}

}  // namespace ds5
