// The board in setup mode. MIT License.
//
// The feature reports are answered in the USB interrupt by ds5e::SetupBoard (protocol core); flash
// writes and restarts wait for loop(). The driver ends a control write's status stage together with
// its data stage, so a SET_REPORT is refused, or not, at its setup stage (SetupBoard::accepts).
#include "setup_mode.h"

#include <Arduino.h>
#include <new>
#include <string.h>

#include "console.h"
#include "storage.h"
#include "usb_device.h"

namespace setup_mode {
namespace {

using usbdev::ControlReply;
using usbdev::Setup;

constexpr uint8_t  kInterface = 0;
constexpr uint8_t  kEpIn = 1;  // 0x81, interrupt: HID needs it, it never sends
constexpr uint16_t kEpInSize = 8;
constexpr uint16_t kConfigLength = 34;
constexpr size_t   kHidDescriptorAt = 18;  // in the configuration descriptor
constexpr uint32_t kRestartDelayMs = 50;   // lets the request that asked for it finish

// As in the mirror: GET_DESCRIPTOR type 0xDB, wIndex 0x5E45 reboots into the bootloader, so that the
// development tools flash the board in either mode.
constexpr uint8_t  kDebugDescriptorType = 0xDB;
constexpr uint16_t kRebootMagic = 0x5E45;

alignas(ds5e::SetupBoard) uint8_t board_storage[sizeof(ds5e::SetupBoard)];
ds5e::SetupBoard* board;

uint8_t device_descriptor[18];
uint8_t config_hs[kConfigLength];
uint8_t config_fs[kConfigLength];
uint8_t qualifier[10] = {10, 0x06, 0x00, 0x02, 0, 0, 0, 64, 1, 0};
uint8_t langids[4] = {4, 0x03, 0x09, 0x04};  // English (United States)
uint8_t manufacturer_string[2 + 2 * 4];
uint8_t product_string[2 + 2 * 10];
uint8_t serial_string[2 + 2 * 16];
uint8_t reply_buffer[64];

volatile bool debug_reboot;
bool          restart_seen;
uint32_t      restart_seen_ms;

void string_descriptor(uint8_t* out, const char* text)
{
    const size_t n = strlen(text);
    out[0] = static_cast<uint8_t>(2 + 2 * n);
    out[1] = 0x03;
    for (size_t i = 0; i < n; ++i) {
        out[2 + 2 * i] = static_cast<uint8_t>(text[i]);
        out[3 + 2 * i] = 0;
    }
}

void build_config(uint8_t* c, uint8_t interval)
{
    const uint8_t config[kConfigLength] = {
        9, 0x02, kConfigLength, 0, 1, 1, 0, 0x80, 50,                     // one interface, bus powered, 100 mA
        9, 0x04, kInterface, 0, 1, 0x03, 0, 0, 0,                         // HID, no boot protocol
        9, 0x21, 0x11, 0x01, 0, 1, 0x22, sizeof ds5e::kSetupReportDescriptor, 0,  // HID 1.11
        7, 0x05, 0x80 | kEpIn, 0x03, kEpInSize, 0, interval,              // interrupt IN
    };
    memcpy(c, config, sizeof config);
}

void reply(ControlReply& r, const void* data, size_t length)
{
    r.kind = ControlReply::In;
    r.data = data;
    r.length = static_cast<uint16_t>(length);
}

bool descriptor(const Setup& s, ControlReply& r)
{
    if (s.bRequest != 0x06 || (s.bmRequestType != 0x80 && s.bmRequestType != 0x81)) return false;
    const uint8_t type = s.wValue >> 8;
    const uint8_t index = s.wValue & 0xFF;
    const bool hs = usbdev::high_speed();
    switch (type) {
    case 0x01:
        reply(r, device_descriptor, sizeof device_descriptor);
        return true;
    case 0x02:  // the configuration at the speed in use
        reply(r, hs ? config_hs : config_fs, kConfigLength);
        return true;
    case 0x06:
        reply(r, qualifier, sizeof qualifier);
        return true;
    case 0x07:  // the configuration at the other speed
        memcpy(reply_buffer, hs ? config_fs : config_hs, kConfigLength);
        reply_buffer[1] = 0x07;
        reply(r, reply_buffer, kConfigLength);
        return true;
    case 0x03:
        switch (index) {
        case 0: reply(r, langids, sizeof langids); return true;
        case 1: reply(r, manufacturer_string, manufacturer_string[0]); return true;
        case 2: reply(r, product_string, product_string[0]); return true;
        case 3: reply(r, serial_string, serial_string[0]); return true;
        }
        return false;
    case 0x21:
        if ((s.wIndex & 0xFF) != kInterface) return false;
        reply(r, config_hs + kHidDescriptorAt, 9);
        return true;
    case 0x22:
        if ((s.wIndex & 0xFF) != kInterface) return false;
        reply(r, ds5e::kSetupReportDescriptor, sizeof ds5e::kSetupReportDescriptor);
        return true;
    case kDebugDescriptorType: {
        if (s.wIndex != kRebootMagic) return false;
        static const uint8_t ack[2] = {2, kDebugDescriptorType};
        reply(r, ack, sizeof ack);
        debug_reboot = true;
        return true;
    }
    }
    return false;
}

bool hid(const Setup& s, ControlReply& r)
{
    if ((s.bmRequestType & 0x7F) != 0x21 || (s.wIndex & 0xFF) != kInterface) return false;
    const uint8_t type = s.wValue >> 8;
    const uint8_t id = s.wValue & 0xFF;
    switch (s.bRequest) {
    case 0x01: {  // GET_REPORT
        if (type != 3) return false;
        const size_t n = board->get_report(id, reply_buffer, sizeof reply_buffer);
        if (n == 0) return false;
        reply(r, reply_buffer, n);
        return true;
    }
    case 0x09:  // SET_REPORT: refused now or never, see above
        if (type != 3 || !board->accepts(id, s.wLength)) return false;
        r.kind = ControlReply::Out;
        r.length = s.wLength;
        return true;
    case 0x0A:  // SET_IDLE
        r.kind = ControlReply::Ack;
        return true;
    }
    return false;
}

void control(const Setup& s, ControlReply& r)
{
    if (descriptor(s, r) || hid(s, r)) return;
    r.kind = ControlReply::Stall;
}

void control_out(const Setup& s, const uint8_t* data, uint16_t length)
{
    if (s.bRequest == 0x09 && (s.bmRequestType & 0x7F) == 0x21) board->set_report(s.wValue & 0xFF, data, length);
}

void configured(uint8_t configuration)
{
    if (configuration) usbdev::configure_in(kEpIn, usbdev::Type::Interrupt, kEpInSize, nullptr);
}

}  // namespace

void begin(const ds5e::SetupBoard::Identity& identity, const ds5e::BoardSetup& stored, uint32_t saves)
{
    board = new (board_storage) ds5e::SetupBoard(identity, stored, saves);

    const uint8_t major = static_cast<uint8_t>(identity.firmware_version >> 16);
    const uint8_t minor = static_cast<uint8_t>(identity.firmware_version >> 8);
    const uint8_t device[18] = {
        18, 0x01, 0x00, 0x02, 0, 0, 0, 64,  // USB 2.0, class per interface, EP0 64 bytes
        DS5E_SETUP_VID & 0xFF, DS5E_SETUP_VID >> 8, DS5E_SETUP_PID & 0xFF, DS5E_SETUP_PID >> 8,
        minor, major, 1, 2, 3, 1,           // bcdDevice; strings: manufacturer, product, serial
    };
    memcpy(device_descriptor, device, sizeof device);
    build_config(config_hs, 7);  // 2^(7-1) microframes: 8 ms
    build_config(config_fs, 8);  // 8 ms
    string_descriptor(manufacturer_string, DS5E_SETUP_MANUFACTURER);
    string_descriptor(product_string, DS5E_SETUP_PRODUCT);
    char serial[17];
    snprintf(serial, sizeof serial, "%08lX%08lX", static_cast<unsigned long>(identity.board_id >> 32),
             static_cast<unsigned long>(identity.board_id & 0xFFFFFFFFu));
    string_descriptor(serial_string, serial);

    usbdev::Callbacks callbacks{};
    callbacks.control = control;
    callbacks.control_out = control_out;
    callbacks.configured = configured;
    usbdev::begin(callbacks);
}

void poll()
{
    // What the USB side asked for: SetupBoard changes in the USB interrupt.
    uint8_t record[ds5e::SetupRecord::kSize];
    NVIC_DISABLE_IRQ(IRQ_USB1);
    const ds5e::SetupBoard::Action action = board->action();
    if (action == ds5e::SetupBoard::Action::Write) memcpy(record, board->record(), sizeof record);
    NVIC_ENABLE_IRQ(IRQ_USB1);

    if (action == ds5e::SetupBoard::Action::Write) {
        const bool ok = storage::store(record);
        console::log("setup: %s", ok ? "written to flash" : "writing flash failed");
        NVIC_DISABLE_IRQ(IRQ_USB1);
        board->write_done(ok);
        NVIC_ENABLE_IRQ(IRQ_USB1);
    } else if (action == ds5e::SetupBoard::Action::Reboot || action == ds5e::SetupBoard::Action::Bootloader
               || debug_reboot) {
        if (!restart_seen) {
            restart_seen = true;
            restart_seen_ms = millis();
        } else if (millis() - restart_seen_ms >= kRestartDelayMs) {
            if (action == ds5e::SetupBoard::Action::Reboot) {
                console::log("setup: restart");
                console::flush();
                __disable_irq();
                usbdev::before_reset();
                SCB_AIRCR = 0x05FA0004;
                while (true) {}
            }
            usbdev::reboot_to_bootloader();
        }
    }

#if !defined(DS5E_RIGHT_LED)
    const uint32_t t = millis() % 1000;
    digitalWriteFast(LED_BUILTIN, t < 60 || (t >= 200 && t < 260));
#endif
}

}  // namespace setup_mode
