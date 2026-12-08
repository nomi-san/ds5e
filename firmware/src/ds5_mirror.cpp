// The DualSense the board presents on USB1. MIT License.
//
// M1 stand-in: descriptors come from a local capture (generated/ds5_capture.h, gitignored and made
// by .local/probes/gen_ds5_capture.py), input reports are neutral and feature reports are not
// answered. From M3 on, the attached controller supplies the descriptors and answers every request.
#include "ds5_mirror.h"

#include <Arduino.h>
#include <string.h>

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
uint8_t input_report[2][kReportSize] __attribute__((aligned(32)));
usbdev::Transfer input_xfer[2];
uint8_t output_report[kReportSize] __attribute__((aligned(32)));
usbdev::Transfer output_xfer;
uint8_t speaker_buffer[2][kSpeakerPacket] __attribute__((aligned(32)));
usbdev::Transfer speaker_xfer[2];
uint8_t mic_silence[kMicBytesPerMs] __attribute__((aligned(32)));
usbdev::Transfer mic_xfer[2];

uint8_t  seq;
uint16_t counter;
volatile bool     reboot_requested;
volatile uint32_t reboot_requested_ms;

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

bool hid(const Setup& s, ControlReply& r)
{
    if ((s.bmRequestType & 0x7F) != 0x21 || (s.wIndex & 0xFF) != kHidInterface) return false;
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

// USB Audio 1.0 requests to the audio interfaces and the isochronous endpoints. Until the pad
// answers them (M4), reads get plausible values: 48 kHz, 0 dB, unmuted.
bool audio(const Setup& s, ControlReply& r)
{
    const uint8_t kind = s.bmRequestType & 0x7F;
    const uint8_t target = s.wIndex & 0xFF;
    const bool to_interface = kind == 0x21 && target <= kMicInterface;
    const bool to_endpoint = kind == 0x22 && (target == 0x01 || target == 0x82);
    if (!to_interface && !to_endpoint) return false;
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
    uint32_t head = 0;
    memcpy(&head, data, length < 4 ? length : 4);
    usbdev::log_event(usbdev::EvControlOut, s.bRequest, s.wValue, head);
}

void input_done(usbdev::Transfer* t)
{
    uint8_t* buffer = reinterpret_cast<uint8_t*>(t->param);
    compose(buffer);
    usbdev::prepare(t, buffer, kReportSize, t->param);
    usbdev::transmit(kEpInput, t);
    ++reports_sent;
}

void output_done(usbdev::Transfer* t)
{
    const uint32_t n = kReportSize - usbdev::remaining(t);
    uint32_t head = 0;
    memcpy(&head, output_report, 4);
    usbdev::log_event(usbdev::EvOutputReport, output_report[0], static_cast<uint16_t>(n), head);
    usbdev::prepare(t, output_report, kReportSize);
    usbdev::receive(kEpOutput, t);
}

void speaker_done(usbdev::Transfer* t)  // the console's audio is not needed: drop it
{
    usbdev::prepare(t, reinterpret_cast<void*>(t->param), kSpeakerPacket, t->param);
    usbdev::receive(kEpSpeaker, t);
}

void mic_done(usbdev::Transfer* t)
{
    usbdev::prepare(t, mic_silence, kMicBytesPerMs);
    usbdev::transmit(kEpMic, t);
}

void configured(uint8_t configuration)
{
    if (configuration == 0) return;
    usbdev::configure_out(kEpSpeaker, usbdev::Type::Isochronous, kSpeakerPacket, speaker_done);
    usbdev::configure_in(kEpMic, usbdev::Type::Isochronous, kMicPacket, mic_done);
    usbdev::configure_out(kEpOutput, usbdev::Type::Interrupt, kReportSize, output_done);
    usbdev::configure_in(kEpInput, usbdev::Type::Interrupt, kReportSize, input_done);
    for (int i = 0; i < 2; ++i) {  // two reports queued: one sent, one ready
        compose(input_report[i]);
        usbdev::prepare(&input_xfer[i], input_report[i], kReportSize,
                        reinterpret_cast<uint32_t>(input_report[i]));
        usbdev::transmit(kEpInput, &input_xfer[i]);
    }
    usbdev::prepare(&output_xfer, output_report, kReportSize);
    usbdev::receive(kEpOutput, &output_xfer);
}

void alternate(uint8_t interface, uint8_t alt)
{
    if (interface == kSpeakerInterface) {
        usbdev::flush_out(kEpSpeaker);
        if (alt != 1) return;
        for (int i = 0; i < 2; ++i) {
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

#endif  // DS5E_HAVE_CAPTURE

}  // namespace

bool begin()
{
#if DS5E_HAVE_CAPTURE
    usbdev::Callbacks callbacks{};
    callbacks.control = control;
    callbacks.control_out = control_out;
    callbacks.configured = configured;
    callbacks.alternate = alternate;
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
#endif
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

}  // namespace ds5
