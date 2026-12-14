// The DualSense the board presents on USB1. MIT License.
//
// Descriptors come from a local capture (generated/ds5_capture.h, gitignored and made by
// .local/probes/gen_ds5_capture.py), which equals what the attached pad reports. With the pad on the
// host port (auth_pad.cpp) the board is a proxy for it: the host's HID and audio class requests go
// to the pad and its answers come back, the pad's input reports go to the host, the host's output
// reports and its speaker stream (speaker and haptics, audio_relay.cpp) to the pad, whose speaker
// interface follows the host's alternate setting. Without the pad, input reports are neutral,
// feature reports are not answered and the speaker stream is dropped. The microphone stays local:
// silence. A board that started with a pad leaves the bus while it is away (follow_pad()).
#include "ds5_mirror.h"

#include <Arduino.h>
#include <atomic>
#include <ds5e/input_report.hpp>
#include <string.h>

#include "audio_relay.h"
#include "auth_pad.h"
#include "console.h"
#include "usb_device.h"

#if __has_include("generated/ds5_capture.h")
#include "generated/ds5_capture.h"
#define DS5E_HAVE_CAPTURE 1
#else
#define DS5E_HAVE_CAPTURE 0
#endif

namespace ds5 {
namespace {

volatile uint32_t reports_sent;

#if DS5E_HAVE_CAPTURE

using usbdev::ControlReply;
using usbdev::Setup;

constexpr uint8_t  kSpeakerInterface = 1;
constexpr uint8_t  kMicInterface = 2;
constexpr uint8_t  kHidInterface = 3;
constexpr uint8_t  kEpSpeaker = 1;  // 0x01 OUT, isochronous, 4 ch 48 kHz
constexpr uint8_t  kEpMic = 2;      // 0x82 IN, isochronous, 2 ch 48 kHz
constexpr uint8_t  kEpOutput = 3;   // 0x03 OUT, interrupt: output report 0x02
constexpr uint8_t  kEpInput = 4;    // 0x84 IN, interrupt: input report 0x01
constexpr uint16_t kSpeakerPacket = 392;
constexpr uint16_t kMicPacket = 196;
constexpr uint16_t kMicBytesPerMs = 192;  // 48 kHz x 2 channels x 16 bits
constexpr uint16_t kReportSize = 64;

// Debug request a console never sends: GET_DESCRIPTOR, type 0xDB, wIndex 0x5E45. The dexbox sends
// it through the hub driver to reboot the board into its bootloader without the Program button.
constexpr uint8_t  kDebugDescriptorType = 0xDB;
constexpr uint16_t kRebootMagic = 0x5E45;

uint8_t scratch[256];
uint8_t input_report[kReportSize] __attribute__((aligned(32)));
usbdev::Transfer input_xfer;
uint8_t output_report[kReportSize] __attribute__((aligned(32)));
usbdev::Transfer output_xfer;
// Isochronous packets the controller can take before the interrupt hands them on: the host sends
// one a millisecond and loses any that finds none queued.
constexpr int kSpeakerTransfers = 4;
uint8_t speaker_buffer[kSpeakerTransfers][kSpeakerPacket] __attribute__((aligned(32)));
usbdev::Transfer speaker_xfer[kSpeakerTransfers];
volatile uint32_t speaker_errors;     // packets the controller flagged
volatile uint8_t  host_speaker_alt;   // the host's alternate setting of the speaker interface
uint8_t mic_silence[kMicBytesPerMs] __attribute__((aligned(32)));
usbdev::Transfer mic_xfer[2];

uint8_t  seq;
uint16_t counter;
volatile bool     reboot_requested;
volatile uint32_t reboot_requested_ms;

// Report sizes in bytes, the ID byte included, by type (1 input, 2 output, 3 feature) and ID, from the
// report descriptor. The pad answers a longer request with the report alone, and the USB library does
// not say how much an IN data stage moved, so requests to the pad ask for exactly this much.
struct ReportSize {
    uint8_t  type;
    uint8_t  id;
    uint16_t bytes;
};
ReportSize report_sizes[48];
size_t     report_size_count;

void add_report_bits(uint8_t type, uint8_t id, uint32_t bits)
{
    for (size_t i = 0; i < report_size_count; ++i) {
        if (report_sizes[i].type == type && report_sizes[i].id == id) {
            report_sizes[i].bytes = static_cast<uint16_t>(report_sizes[i].bytes + bits);  // bits for now
            return;
        }
    }
    if (report_size_count < sizeof report_sizes / sizeof report_sizes[0])
        report_sizes[report_size_count++] = ReportSize{type, id, static_cast<uint16_t>(bits)};
}

void parse_report_sizes(const uint8_t* d, size_t n)
{
    uint32_t size_bits = 0, count = 0;
    uint8_t id = 0;
    for (size_t i = 0; i < n;) {
        const uint8_t prefix = d[i];
        if (prefix == 0xFE) {  // long item
            if (i + 1 >= n) break;
            i += 3u + d[i + 1];
            continue;
        }
        const size_t len = (prefix & 3) == 3 ? 4 : (prefix & 3);
        if (i + 1 + len > n) break;
        uint32_t value = 0;
        for (size_t k = 0; k < len; ++k) value |= static_cast<uint32_t>(d[i + 1 + k]) << (8 * k);
        switch (prefix & 0xFC) {
        case 0x74: size_bits = value; break;                      // Report Size
        case 0x94: count = value; break;                          // Report Count
        case 0x84: id = static_cast<uint8_t>(value); break;       // Report ID
        case 0x80: add_report_bits(1, id, size_bits * count); break;  // Input
        case 0x90: add_report_bits(2, id, size_bits * count); break;  // Output
        case 0xB0: add_report_bits(3, id, size_bits * count); break;  // Feature
        }
        i += 1 + len;
    }
    for (size_t i = 0; i < report_size_count; ++i) {
        ReportSize& r = report_sizes[i];
        r.bytes = static_cast<uint16_t>((r.bytes + 7) / 8 + (r.id ? 1 : 0));
    }
}

uint16_t report_bytes(uint8_t type, uint8_t id)
{
    for (size_t i = 0; i < report_size_count; ++i)
        if (report_sizes[i].type == type && report_sizes[i].id == id) return report_sizes[i].bytes;
    return 0;
}

// One forwarded request at a time, as endpoint 0 itself has one. The USB1 interrupt fills `fwd`
// (with the OUT data of a write) and sets `waiting`; loop() runs it on the pad and ends the host's
// deferred request with the pad's answer.
struct Forward {
    volatile bool waiting = false;
    uint32_t      token = 0;
    usbdev::Setup setup{};
    uint16_t      ask = 0;  // wLength sent to the pad
    uint16_t      out_length = 0;
    uint8_t       out[auth_pad::kMaxControl];
};
Forward       fwd;
bool          fwd_running = false;
uint32_t      run_token = 0;
usbdev::Setup run_setup{};
uint16_t      run_ask = 0;
uint32_t      run_started_us = 0;
uint8_t       run_out[auth_pad::kMaxControl];
uint32_t      forwarded = 0;

// The host's latest output report for the pad, sent from loop().
uint8_t           pending_output[kReportSize];
volatile uint16_t pending_output_length;
volatile bool     pending_output_ready;
uint32_t          outputs_dropped;
volatile uint32_t outputs_received;

// The input endpoint holds one report at a time, and each of the pad's reports goes out at most
// once: a host poll that finds nothing new gets a NAK and the next report a poll later. Refilling
// the endpoint with the newest report on every poll instead sends one twice whenever the pad's
// clock runs behind the host's, with the same sequence number and trailing check bytes, which a
// real controller never does.
volatile bool     input_queued;
uint32_t          input_last;      // the pad's input_count() of the last report queued
volatile uint32_t inputs_waited;   // polls that left the endpoint waiting for the pad
volatile uint32_t inputs_skipped;  // pad reports a newer one replaced before they went out
volatile char     inject;          // development: 'D' repeats one report, 'K' leaves one out
volatile uint32_t injected;
volatile uint32_t overlay_until;   // development: millis() until which the left stick is replaced
volatile uint8_t  overlay_x;
volatile uint8_t  overlay_y;

// What the console reads: the pad's own reports (passthrough), or with the host's state written in.
// loop() fills the buffer the interrupts do not read and then flips `published_index`; the interrupts
// preempt loop() and never each other, so no buffer is read while it is written.
struct Published {
    ds5e_state state;
    bool       passthrough;
    uint32_t   version;
};
Published           published[2] = {{{}, true, 0}, {{}, true, 0}};
volatile uint8_t    published_index;
uint32_t            published_version;
ds5e::InputComposer composer;      // the interrupts'; loop() sets its calibration with both masked
volatile uint32_t   sent_version;  // the newest version a report carried, and when its first went out
volatile uint32_t   sent_at_us;
volatile bool       sent_any;

// The console's output reports, on their way to the host session.
struct LinkOutput {
    uint8_t bytes[kReportSize];
    uint8_t length;
};
constexpr uint8_t kLinkOutputs = 8;
LinkOutput        link_outputs[kLinkOutputs];
volatile uint8_t  link_output_head;  // written by the interrupt
volatile uint8_t  link_output_tail;  // by loop()
volatile uint32_t link_outputs_lost;

volatile uint32_t last_input_done_us;
volatile uint32_t poll_interval_x16;  // µs between the console's input reads, smoothed, times 16
uint32_t          failed;             // console requests that could not be answered

// A neutral input report 0x01 whose counters and timestamps advance like the controller's
// (layout verified by the P1 probes).
void compose(uint8_t* r)
{
    memset(r, 0, kReportSize);
    r[0] = 0x01;
    r[1] = r[2] = r[3] = r[4] = 0x80;  // sticks centered
    r[7] = seq++;
    r[8] = 0x08;                       // hat released, no buttons
    ++counter;
    r[12] = counter & 0xFF;
    r[13] = counter >> 8;
    r[25] = 0x20;                      // accel y = +8192 (1 g): at rest and level
    const uint32_t ts = micros() * 3;  // sensor timestamp, ~1/3 us per unit
    memcpy(r + 28, &ts, sizeof ts);
    r[33] = 0x80;                      // touch points inactive
    r[37] = 0x80;
    memcpy(r + 49, &ts, sizeof ts);
    r[53] = 0x10;                      // status as observed with the pad on USB
}

void reply(ControlReply& r, const void* data, size_t length)
{
    r.kind = ControlReply::In;
    r.data = data;
    r.length = static_cast<uint16_t>(length);
}

void reply_retyped(ControlReply& r, const uint8_t* src, size_t length, uint8_t type)
{
    memcpy(scratch, src, length);
    scratch[1] = type;
    reply(r, scratch, length);
}

const uint8_t* hid_descriptor()
{
    const uint8_t* c = ds5_capture_config_hs;
    bool in_hid = false;
    for (size_t i = 0; i + 2 <= sizeof ds5_capture_config_hs && c[i] >= 2; i += c[i]) {
        if (c[i + 1] == 0x04) in_hid = c[i + 2] == kHidInterface;
        else if (c[i + 1] == 0x21 && in_hid) return c + i;
    }
    return nullptr;
}

bool descriptor(const Setup& s, ControlReply& r)
{
    if (s.bRequest != 0x06 || (s.bmRequestType != 0x80 && s.bmRequestType != 0x81)) return false;
    const uint8_t type = s.wValue >> 8;
    const uint8_t index = s.wValue & 0xFF;
    const bool hs = usbdev::high_speed();
    switch (type) {
    case 0x01:
        reply(r, ds5_capture_device, sizeof ds5_capture_device);
        return true;
    case 0x02:  // configuration for the speed in use
        if (hs) reply(r, ds5_capture_config_hs, sizeof ds5_capture_config_hs);
        else reply_retyped(r, ds5_capture_config_other, sizeof ds5_capture_config_other, 0x02);
        return true;
    case 0x07:  // the configuration at the other speed
        if (hs) reply(r, ds5_capture_config_other, sizeof ds5_capture_config_other);
        else reply_retyped(r, ds5_capture_config_hs, sizeof ds5_capture_config_hs, 0x07);
        return true;
    case 0x06:
        reply(r, ds5_capture_qualifier, sizeof ds5_capture_qualifier);
        return true;
    case 0x03:
        if (index == 0) {
            static const uint8_t langids[4] = {4, 3, DS5_CAPTURE_LANGID & 0xFF, DS5_CAPTURE_LANGID >> 8};
            reply(r, langids, sizeof langids);
            return true;
        }
#ifdef DS5_CAPTURE_MANUFACTURER_INDEX
        if (index == DS5_CAPTURE_MANUFACTURER_INDEX) {
            reply(r, ds5_capture_manufacturer, sizeof ds5_capture_manufacturer);
            return true;
        }
#endif
#ifdef DS5_CAPTURE_PRODUCT_INDEX
        if (index == DS5_CAPTURE_PRODUCT_INDEX) {
            reply(r, ds5_capture_product, sizeof ds5_capture_product);
            return true;
        }
#endif
        return false;
    case 0x21:
        if (const uint8_t* h = hid_descriptor()) {
            reply(r, h, h[0]);
            return true;
        }
        return false;
    case 0x22:  // report descriptor; the controller also answers it with a device recipient
        if ((s.wIndex & 0xFF) != kHidInterface) return false;
        reply(r, ds5_capture_report, sizeof ds5_capture_report);
        return true;
    case kDebugDescriptorType:
        if (s.wIndex != kRebootMagic) return false;
        static const uint8_t ack[2] = {2, kDebugDescriptorType};
        reply(r, ack, sizeof ack);
        reboot_requested_ms = millis();
        reboot_requested = true;
        return true;
    }
    return false;
}

// Takes a HID class request for the pad: deferred until loop() has its answer.
bool forward(const Setup& s, ControlReply& r)
{
    if (!auth_pad::present() || s.wLength > auth_pad::kMaxControl) return false;
    uint16_t ask = s.wLength;
    if (s.bRequest == 0x01 && (s.bmRequestType & 0x80)) {  // GET_REPORT: the report's own size at most
        const uint16_t size = report_bytes(static_cast<uint8_t>(s.wValue >> 8), s.wValue & 0xFF);
        if (size && size < ask) ask = size;
    }
    fwd.setup = s;
    fwd.token = usbdev::control_token();
    fwd.ask = ask;
    fwd.out_length = 0;
    if (!(s.bmRequestType & 0x80) && s.wLength) {  // the data stage first, then waiting
        r.kind = ControlReply::Out;
        r.length = s.wLength;
        r.defer_status = true;
    } else {
        r.kind = ControlReply::Defer;
        fwd.waiting = true;
    }
    return true;
}

bool hid(const Setup& s, ControlReply& r)
{
    if ((s.bmRequestType & 0x7F) != 0x21 || (s.wIndex & 0xFF) != kHidInterface) return false;
    if (forward(s, r)) return true;
    static uint8_t one[1];
    switch (s.bRequest) {
    case 0x01: {  // GET_REPORT: input only for now; feature reports come from the pad (M3)
        if ((s.wValue >> 8) != 1 || (s.wValue & 0xFF) != 0x01) return false;
        compose(scratch);
        reply(r, scratch, kReportSize);
        return true;
    }
    case 0x02:  // GET_IDLE
        one[0] = 0;
        reply(r, one, 1);
        return true;
    case 0x03:  // GET_PROTOCOL: report protocol
        one[0] = 1;
        reply(r, one, 1);
        return true;
    case 0x09:  // SET_REPORT
        r.kind = s.wLength ? ControlReply::Out : ControlReply::Ack;
        r.length = s.wLength;
        return true;
    case 0x0A:  // SET_IDLE
    case 0x0B:  // SET_PROTOCOL
        r.kind = ControlReply::Ack;
        return true;
    }
    return false;
}

// USB Audio 1.0 requests to the audio interfaces and the isochronous endpoints: the pad answers them
// (volume and mute reach it so). Without the pad, reads get plausible values: 48 kHz, 0 dB, unmuted.
bool audio(const Setup& s, ControlReply& r)
{
    const uint8_t kind = s.bmRequestType & 0x7F;
    const uint8_t target = s.wIndex & 0xFF;
    const bool to_interface = kind == 0x21 && target <= kMicInterface;
    const bool to_endpoint = kind == 0x22 && (target == 0x01 || target == 0x82);
    if (!to_interface && !to_endpoint) return false;
    if (forward(s, r)) return true;
    if (!(s.bmRequestType & 0x80)) {  // SET_*
        r.kind = s.wLength ? ControlReply::Out : ControlReply::Ack;
        r.length = s.wLength;
        return true;
    }
    static uint8_t value[4];
    memset(value, 0, sizeof value);
    if (s.wLength == 3) {  // sampling frequency
        value[0] = 0x80;
        value[1] = 0xBB;
    } else if (s.wLength == 2) {  // volume, 1/256 dB: MIN -60 dB, RES 1 dB, CUR and MAX 0 dB
        const int16_t v = s.bRequest == 0x82 ? -15360 : s.bRequest == 0x84 ? 256 : 0;
        value[0] = static_cast<uint8_t>(v & 0xFF);
        value[1] = static_cast<uint8_t>(static_cast<uint16_t>(v) >> 8);
    }
    reply(r, value, s.wLength < sizeof value ? s.wLength : sizeof value);
    return true;
}

void control(const Setup& s, ControlReply& r)
{
    if (descriptor(s, r) || hid(s, r) || audio(s, r)) return;
    r.kind = ControlReply::Stall;
}

void control_out(const Setup& s, const uint8_t* data, uint16_t length)
{
    // A forwarded write: always on to service_forward(), which stalls it if the pad is gone by now.
    if (fwd.token == usbdev::control_token() && fwd.setup.bmRequestType == s.bmRequestType &&
        fwd.setup.bRequest == s.bRequest && fwd.setup.wValue == s.wValue && fwd.setup.wIndex == s.wIndex &&
        !(s.bmRequestType & 0x80)) {
        const uint16_t n = length < sizeof fwd.out ? length : sizeof fwd.out;
        memcpy(fwd.out, data, n);
        fwd.out_length = n;
        fwd.ask = n;
        fwd.waiting = true;
        return;
    }
    uint32_t head = 0;
    memcpy(&head, data, length < 4 ? length : 4);
    usbdev::log_event(usbdev::EvControlOut, s.bRequest, s.wValue, head);
}

// Queues the next input report while the endpoint holds none: the pad's newest one if the host does
// not have it yet, else (no pad) a neutral one. Runs in the USB1 interrupt (a report went out), in
// the USB2 one (the pad sent one) or in loop() with both masked; the two interrupts share a
// priority, so neither runs inside the other.
void feed_input()
{
    if (input_queued || !usbdev::configuration()) return;
    const Published& in = published[published_index];
    if (!auth_pad::present()) {
        if (kPassthroughOnly) return;  // no synthetic input while waiting to detach
        compose(input_report);
    } else if (!kPassthroughOnly && inject == 'D' && input_last) {  // the last report once more
        inject = 0;
        ++injected;
    } else {
        size_t length = 0;
        uint32_t skipped = 0;
        if (!auth_pad::newer_input(input_last, input_report, length, skipped)) return;  // wait for it
        inputs_skipped += skipped;
        if (!kPassthroughOnly && inject == 'K') {  // leave this one out
            inject = 0;
            ++injected;
            return;
        }
        if (length != kReportSize) {
            if (kPassthroughOnly) return;
            compose(input_report);
        }
    }
    if (!kPassthroughOnly && !in.passthrough) composer.apply(in.state, input_report);
    if (!kPassthroughOnly && overlay_until && static_cast<int32_t>(millis() - overlay_until) < 0) {
        input_report[1] = overlay_x;
        input_report[2] = overlay_y;
    }
    usbdev::prepare(&input_xfer, input_report, kReportSize);
    usbdev::transmit(kEpInput, &input_xfer);
    input_queued = true;
    ++reports_sent;
    if (!kPassthroughOnly && !in.passthrough && (!sent_any || sent_version != in.version)) {
        sent_version = in.version;
        sent_at_us = micros();
        sent_any = true;
    }
}

void input_done(usbdev::Transfer*)
{
    const uint32_t now = micros();
    const uint32_t interval = now - last_input_done_us;
    if (last_input_done_us && interval < 100'000) {
        const uint32_t avg = poll_interval_x16;
        poll_interval_x16 = avg ? avg + (static_cast<int32_t>(interval * 16 - avg) / 16) : interval * 16;
    }
    last_input_done_us = now;
    input_queued = false;
    feed_input();
    if (!input_queued) ++inputs_waited;
}

void pad_input_arrived() { feed_input(); }

// Masks both USB interrupts for a scope, restoring them as they were.
class UsbIrqMask {
public:
    UsbIrqMask() : device_(NVIC_IS_ENABLED(IRQ_USB1)), host_(NVIC_IS_ENABLED(IRQ_USB2))
    {
        NVIC_DISABLE_IRQ(IRQ_USB1);
        NVIC_DISABLE_IRQ(IRQ_USB2);
    }
    ~UsbIrqMask()
    {
        if (host_) NVIC_ENABLE_IRQ(IRQ_USB2);
        if (device_) NVIC_ENABLE_IRQ(IRQ_USB1);
    }

private:
    bool device_;
    bool host_;
};

void output_done(usbdev::Transfer* t)
{
    const uint32_t n = kReportSize - usbdev::remaining(t);
    ++outputs_received;
    const uint8_t head = link_output_head;
    const uint8_t next = static_cast<uint8_t>((head + 1) % kLinkOutputs);
    if (next == link_output_tail) {
        ++link_outputs_lost;
    } else {
        memcpy(link_outputs[head].bytes, output_report, n);
        link_outputs[head].length = static_cast<uint8_t>(n);
        link_output_head = next;
    }
    if (auth_pad::present()) {  // for the pad, sent from loop(); the newest wins
        if (pending_output_ready) ++outputs_dropped;
        memcpy(pending_output, output_report, n);
        pending_output_length = static_cast<uint16_t>(n);
        pending_output_ready = true;
    } else {
        uint32_t head = 0;
        memcpy(&head, output_report, 4);
        usbdev::log_event(usbdev::EvOutputReport, output_report[0], static_cast<uint16_t>(n), head);
    }
    usbdev::prepare(t, output_report, kReportSize);
    usbdev::receive(kEpOutput, t);
}

void speaker_done(usbdev::Transfer* t)  // one packet of the host's speaker stream: on to the pad
{
    constexpr uint32_t kTransferErrors = 0x68;  // halted, data buffer error, transaction error
    const uint8_t* data = reinterpret_cast<const uint8_t*>(t->param);
    if (t->token & kTransferErrors) {
        ++speaker_errors;
    } else {
        audio_relay::push(data, kSpeakerPacket - usbdev::remaining(t));
    }
    usbdev::prepare(t, data, kSpeakerPacket, t->param);
    usbdev::receive(kEpSpeaker, t);
}

void mic_done(usbdev::Transfer* t)
{
    usbdev::prepare(t, mic_silence, kMicBytesPerMs);
    usbdev::transmit(kEpMic, t);
}

void configured(uint8_t configuration)
{
    host_speaker_alt = 0;  // a (re)configuration puts every interface at alternate setting 0
    if (configuration == 0) return;
    usbdev::configure_out(kEpSpeaker, usbdev::Type::Isochronous, kSpeakerPacket, speaker_done);
    usbdev::configure_in(kEpMic, usbdev::Type::Isochronous, kMicPacket, mic_done);
    usbdev::configure_out(kEpOutput, usbdev::Type::Interrupt, kReportSize, output_done);
    usbdev::configure_in(kEpInput, usbdev::Type::Interrupt, kReportSize, input_done);
    input_queued = false;
    input_last = 0;
    feed_input();
    usbdev::prepare(&output_xfer, output_report, kReportSize);
    usbdev::receive(kEpOutput, &output_xfer);
}

void alternate(uint8_t interface, uint8_t alt)
{
    if (interface == kSpeakerInterface) {
        host_speaker_alt = alt;  // service_speaker() gives the pad the same
        usbdev::flush_out(kEpSpeaker);
        if (alt != 1) return;
        for (int i = 0; i < kSpeakerTransfers; ++i) {
            usbdev::prepare(&speaker_xfer[i], speaker_buffer[i], kSpeakerPacket,
                            reinterpret_cast<uint32_t>(speaker_buffer[i]));
            usbdev::receive(kEpSpeaker, &speaker_xfer[i]);
        }
    } else if (interface == kMicInterface) {
        usbdev::flush_in(kEpMic);
        if (alt != 1) return;
        for (int i = 0; i < 2; ++i) {
            usbdev::prepare(&mic_xfer[i], mic_silence, kMicBytesPerMs);
            usbdev::transmit(kEpMic, &mic_xfer[i]);
        }
    }
}

// The board's own requests on the pad's endpoint 0, between the host's: the pad's motion calibration
// (feature report 0x05), read once per claim for the host's motion data, and the speaker interface's
// alternate setting, which follows the host's (or a test tone's).
enum class BoardJob : uint8_t { SpeakerAlt, Calibration };
bool     board_running;
bool     board_waiting;
BoardJob board_job;
uint8_t  board_alt;
uint32_t board_started_us;
uint32_t board_failed_ms;
bool     board_failed;
uint8_t  pad_speaker_alt;     // what the pad has; a newly claimed pad starts at 0
uint32_t pad_claims_seen;
uint32_t calibration_claim;   // the claim whose calibration was read (or given up on); 0: none
uint32_t calibration_tries_claim;
uint8_t  calibration_tries;

void queue_board_job(BoardJob job)
{
    board_job = job;
    board_waiting = true;
}

bool service_board_request()
{
    if (!board_running) {
        if (!board_waiting) return false;
        board_waiting = false;
        auth_pad::Setup p;
        if (board_job == BoardJob::Calibration) {
            p.bmRequestType = 0xA1;  // class, to an interface, device to host
            p.bRequest = 0x01;       // GET_REPORT, feature
            p.wValue = 0x0300 | ds5e::kCalibrationReportId;
            p.wIndex = kHidInterface;
            p.wLength = ds5e::kCalibrationReportSize;
        } else {
            p.bmRequestType = 0x01;  // standard, to an interface
            p.bRequest = 0x0B;       // SET_INTERFACE
            p.wValue = board_alt;
            p.wIndex = auth_pad::speaker_interface();
            p.wLength = 0;
        }
        board_started_us = micros();
        if (!auth_pad::start_control(p)) {
            board_failed = true;
            board_failed_ms = millis();
            return false;
        }
        board_running = true;
        return true;
    }
    const uint8_t* data = nullptr;
    uint16_t length = 0;
    const auth_pad::Status st = auth_pad::control_status(data, length);
    if (st == auth_pad::Status::Pending) return true;
    board_running = false;
    const bool ok = st == auth_pad::Status::Done;
    board_failed = !ok;
    board_failed_ms = millis();
    const unsigned long us = micros() - board_started_us;
    if (board_job == BoardJob::Calibration) {
        ds5e::ImuCalibration calibration;
        const bool parsed = ok && calibration.parse(data, length);
        if (parsed) {
            UsbIrqMask mask;
            composer.set_calibration(calibration);
        }
        if (parsed || ++calibration_tries >= 3) calibration_claim = auth_pad::claims();
        console::log("link: pad motion calibration %s in %lu us", parsed ? "read" : ok ? "NOT USABLE" : "FAILED", us);
        return false;
    }
    pad_speaker_alt = ok ? board_alt : 0xFF;
    console::log("audio: pad interface %u alt %u: %s in %lu us", auth_pad::speaker_interface(), board_alt,
                 ok ? "done" : "FAILED", us);
    return false;
}

// Reads the calibration of each newly claimed pad (three tries).
void service_calibration()
{
    const uint32_t claims = auth_pad::claims();
    if (!auth_pad::present() || calibration_claim == claims) return;
    if (calibration_tries_claim != claims) {
        calibration_tries_claim = claims;
        calibration_tries = 0;
    }
    if (board_running || board_waiting) return;
    if (board_failed && millis() - board_failed_ms < 1000) return;
    queue_board_job(BoardJob::Calibration);
}

// From loop(): starts a waiting request on the pad, or ends the running one with its answer.
void service_forward()
{
    if (!fwd_running) {
        if (board_running) {  // the host's next request waits for the board's to end
            service_board_request();
            return;
        }
        NVIC_DISABLE_IRQ(IRQ_USB1);
        const bool ready = fwd.waiting;
        if (ready) {
            fwd.waiting = false;
            run_token = fwd.token;
            run_setup = fwd.setup;
            run_ask = fwd.ask;
            memcpy(run_out, fwd.out, fwd.out_length);
        }
        NVIC_ENABLE_IRQ(IRQ_USB1);
        if (!ready) {
            service_board_request();  // the board's turn
            return;
        }
        auth_pad::Setup p;
        p.bmRequestType = run_setup.bmRequestType;
        p.bRequest = run_setup.bRequest;
        p.wValue = run_setup.wValue;
        p.wIndex = run_setup.wIndex;
        p.wLength = run_ask;
        run_started_us = micros();
        if (auth_pad::start_control(p, run_out)) {
            fwd_running = true;
            return;
        }
        const bool open = usbdev::stall_control(run_token);
        ++failed;
        console::log("proxy: %02X %02X %04X %04X %u: pad busy or gone, stalled%s", run_setup.bmRequestType,
                     run_setup.bRequest, run_setup.wValue, run_setup.wIndex, run_setup.wLength,
                     open ? "" : " (host moved on)");
        return;
    }
    const uint8_t* data = nullptr;
    uint16_t length = 0;
    const auth_pad::Status st = auth_pad::control_status(data, length);
    if (st == auth_pad::Status::Pending) return;
    fwd_running = false;
    const uint32_t us = micros() - run_started_us;
    const bool in = run_setup.bmRequestType & 0x80;
    const bool ok = st == auth_pad::Status::Done;
    bool open;
    if (!ok) ++failed;
    if (!ok) open = usbdev::stall_control(run_token);
    else if (in) open = usbdev::complete_in(run_token, data, length);
    else open = usbdev::complete_status(run_token);
    if (ok) ++forwarded;
    console::log("proxy: %02X %02X %04X %04X %u: %s %u bytes in %lu us%s", run_setup.bmRequestType,
                 run_setup.bRequest, run_setup.wValue, run_setup.wIndex, run_setup.wLength,
                 ok ? (in ? "in" : "out") : "STALL", ok ? run_ask : 0u, static_cast<unsigned long>(us),
                 open ? "" : " (host moved on)");
}

// The pad's speaker interface follows the host's alternate setting, or a test tone's need; the relay
// runs while the pad's is at 1.
void service_speaker()
{
    const uint32_t claims = auth_pad::claims();
    if (claims != pad_claims_seen) {  // a newly claimed pad has every interface at alternate setting 0
        pad_claims_seen = claims;
        pad_speaker_alt = 0;
        board_failed = false;
    }
    const bool usable = auth_pad::present() && auth_pad::speaker_interface() != 0xFF;
    const bool host_on = usbdev::configuration() && host_speaker_alt == 1;
    const uint8_t want = host_on || audio_relay::wants_stream() ? 1 : 0;
    const bool on = usable && want == 1 && pad_speaker_alt == 1 && auth_pad::speaker_ready();
    if (audio_relay::set_output(on)) console::log("audio: relay to the pad %s", on ? "on" : "off");
    if (!usable || pad_speaker_alt == want || board_running || board_waiting) return;
    if (board_failed && millis() - board_failed_ms < 1000) return;  // a failed request again a second later
    board_alt = want;
    queue_board_job(BoardJob::SpeakerAlt);
}

// The board stays on USB1 only while the pad it started with is there. The console authenticates a
// controller when it attaches, through the pad, and a pad that came back (unplugged, or its supply
// dipped) has lost what it agreed with the console, which keeps the old session. So the board leaves
// the bus when the pad goes, or comes back between two passes, and returns as a newly plugged
// controller once the pad is claimed again.
constexpr uint32_t kOffBusMs = 500;  // long enough for any host to see the unplug
bool     follow_pad_presence;      // the board started with a pad
uint32_t bus_claim;                // the pad claim the host's attachment belongs to
bool     off_bus;
uint32_t off_bus_ms;

void follow_pad()
{
    if (!follow_pad_presence) return;
    const bool present = auth_pad::present();
    const uint32_t claims = auth_pad::claims();
    if (!off_bus) {
        if (present && claims == bus_claim) return;
        usbdev::detach();
        off_bus = true;
        off_bus_ms = millis();
        console::log("usb: off the bus until the pad is back");
        return;
    }
    if (!present || millis() - off_bus_ms < kOffBusMs) return;
    bus_claim = claims;
    off_bus = false;
    usbdev::attach();
    console::log("usb: on the bus again with the pad: the host sees a newly plugged controller");
}

void service_output()
{
    if (!pending_output_ready) return;
    uint8_t report[kReportSize];
    NVIC_DISABLE_IRQ(IRQ_USB1);
    const uint16_t n = pending_output_length;
    memcpy(report, pending_output, n);
    NVIC_ENABLE_IRQ(IRQ_USB1);
    if (auth_pad::send_output(report, n)) pending_output_ready = false;  // else again next time
}

// The relay's counters: every minute, and a second after a poll waited or a report was skipped.
void log_relay()
{
    static uint32_t logged_ms, logged_waits, logged_skips, logged_injected;
    if (!usbdev::configuration()) return;
    const uint32_t now = millis();
    const uint32_t waits = inputs_waited, skips = inputs_skipped, inj = injected;
    const bool news = waits != logged_waits || skips != logged_skips || inj != logged_injected;
    if (!(news && now - logged_ms >= 1000) && now - logged_ms < 60000) return;
    console::log("mirror: %lu inputs sent, %lu waits, %lu skipped, %lu injected; %lu outputs, %lu to pad, "
                 "%lu dropped; %lu speaker errors",
                 static_cast<unsigned long>(reports_sent), static_cast<unsigned long>(waits),
                 static_cast<unsigned long>(skips), static_cast<unsigned long>(inj),
                 static_cast<unsigned long>(outputs_received),
                 static_cast<unsigned long>(auth_pad::output_count()),
                 static_cast<unsigned long>(outputs_dropped), static_cast<unsigned long>(speaker_errors));
    logged_ms = now;
    logged_waits = waits;
    logged_skips = skips;
    logged_injected = inj;
}

#endif  // DS5E_HAVE_CAPTURE

}  // namespace

bool begin()
{
#if DS5E_HAVE_CAPTURE
    parse_report_sizes(ds5_capture_report, sizeof ds5_capture_report);
    audio_relay::begin();
    usbdev::Callbacks callbacks{};
    callbacks.control = control;
    callbacks.control_out = control_out;
    callbacks.configured = configured;
    callbacks.alternate = alternate;
    auth_pad::set_input_listener(pad_input_arrived);
    follow_pad_presence = auth_pad::present();
    bus_claim = auth_pad::claims();
    usbdev::begin(callbacks);
    return true;
#else
    return false;
#endif
}

void poll()
{
#if DS5E_HAVE_CAPTURE
    // Let the status stage of the debug request finish before the bootloader takes USB1.
    if (reboot_requested && millis() - reboot_requested_ms >= 50) usbdev::reboot_to_bootloader();
    follow_pad();
    service_forward();
    service_calibration();
    service_output();
    service_speaker();
    audio_relay::poll();
    if (!input_queued && !auth_pad::present()) {  // the pad left while the endpoint waited for it
        UsbIrqMask mask;
        feed_input();
    }
    log_relay();
#endif
    if (kPassthroughOnly) return;  // the host link owns the LED
    // LED: blinking about twice a second while the host reads input reports, a short flash every
    // two seconds otherwise.
    static uint32_t last_reports;
    const uint32_t sent = reports_sent;
    if (usbdev::configuration() && sent != last_reports) {
        digitalWriteFast(LED_BUILTIN, (sent / 125) & 1);
        last_reports = sent;
    } else if (!usbdev::configuration()) {
        digitalWriteFast(LED_BUILTIN, (millis() % 2000) < 50);
    }
}

uint32_t input_reports_sent() { return reports_sent; }

uint32_t set_input(bool passthrough, const ds5e_state& state)
{
#if DS5E_HAVE_CAPTURE
    const uint8_t next = static_cast<uint8_t>(published_index ^ 1);
    Published& p = published[next];
    p.state = state;
    p.passthrough = passthrough;
    p.version = ++published_version;
    std::atomic_signal_fence(std::memory_order_seq_cst);  // the interrupts see it whole
    published_index = next;
    return p.version;
#else
    (void)passthrough;
    (void)state;
    return 0;
#endif
}

bool input_sent(uint32_t& version, uint32_t& at_us)
{
#if DS5E_HAVE_CAPTURE
    UsbIrqMask mask;
    if (!sent_any) return false;
    version = sent_version;
    at_us = sent_at_us;
    return true;
#else
    (void)version;
    (void)at_us;
    return false;
#endif
}

bool pop_output_report(uint8_t* report, size_t& length)
{
#if DS5E_HAVE_CAPTURE
    const uint8_t tail = link_output_tail;
    if (tail == link_output_head) return false;
    length = link_outputs[tail].length;
    memcpy(report, link_outputs[tail].bytes, length);
    std::atomic_signal_fence(std::memory_order_seq_cst);  // the interrupts see it whole
    link_output_tail = static_cast<uint8_t>((tail + 1) % kLinkOutputs);
    return true;
#else
    (void)report;
    (void)length;
    return false;
#endif
}

uint16_t poll_interval_us()
{
#if DS5E_HAVE_CAPTURE
    const uint32_t us = (poll_interval_x16 + 8) / 16;
    return static_cast<uint16_t>(us < 0xFFFF ? us : 0xFFFF);
#else
    return 0;
#endif
}

uint32_t requests_forwarded()
{
#if DS5E_HAVE_CAPTURE
    return forwarded;
#else
    return 0;
#endif
}

uint32_t requests_failed()
{
#if DS5E_HAVE_CAPTURE
    return failed;
#else
    return 0;
#endif
}

void inject_input(char kind)
{
#if DS5E_HAVE_CAPTURE
    if (kind == 'D' || kind == 'K') inject = kind;
#else
    (void)kind;
#endif
}

void overlay_stick(uint8_t x, uint8_t y, uint16_t ms)
{
#if DS5E_HAVE_CAPTURE
    overlay_x = x;
    overlay_y = y;
    overlay_until = (millis() + ms) | 1;  // 0 means none
#else
    (void)x;
    (void)y;
    (void)ms;
#endif
}

}  // namespace ds5
