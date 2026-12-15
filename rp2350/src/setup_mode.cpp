// USB setup mode: vendor HID device (1209:0001) implementing docs/setup-protocol.md. MIT License.
#include "setup_mode.h"

#include <new>
#include <stdio.h>
#include <string.h>

#include "board_pins.h"
#include "console.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "pico/time.h"
#include "storage.h"
#include "usb_device.h"

namespace setup_mode {
namespace {

using usbdev::ControlReply;
using usbdev::Setup;

constexpr uint8_t  kInterface = 0;
constexpr uint8_t  kEpIn = 1;  // 0x81, interrupt IN (required by HID, never sends)
constexpr uint16_t kEpInSize = 8;
constexpr uint16_t kConfigLength = 34;
constexpr size_t   kHidDescriptorAt = 18;
constexpr uint32_t kRestartDelayUs = 50'000u;

// Debug descriptor that enters USB BOOTSEL without touching BOOTSEL button.
constexpr uint8_t  kDebugDescriptorType = 0xDBu;
constexpr uint16_t kRebootMagic = 0x5E45u;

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

alignas(ds5e::SetupBoard) uint8_t board_storage[sizeof(ds5e::SetupBoard)];
ds5e::SetupBoard* board = nullptr;

uint8_t device_descriptor[18];
uint8_t config_fs[kConfigLength];
uint8_t langids[4] = {4, 0x03, 0x09, 0x04};  // English (United States)
uint8_t manufacturer_string[2 + 2 * 4];
uint8_t product_string[2 + 2 * 10];
uint8_t serial_string[2 + 2 * 16];
uint8_t reply_buffer[64];

volatile bool debug_reboot = false;
bool          restart_seen = false;
uint32_t      restart_seen_us = 0;
Reboot        ready_reboot = Reboot::None;

void build_string_descriptor(uint8_t* out, const char* text)
{
    const size_t n = strlen(text);
    out[0] = static_cast<uint8_t>(2 + 2 * n);
    out[1] = 0x03;
    for (size_t i = 0; i < n; ++i) {
        out[2 + 2 * i] = static_cast<uint8_t>(text[i]);
        out[3 + 2 * i] = 0;
    }
}

void build_config_fs(uint8_t* c)
{
    const uint8_t config[kConfigLength] = {
        9, 0x02, kConfigLength, 0, 1, 1, 0, 0x80, 50,                                     // 1 interface, bus powered, 100 mA
        9, 0x04, kInterface, 0, 1, 0x03, 0, 0, 0,                                         // HID, no boot protocol
        9, 0x21, 0x11, 0x01, 0, 1, 0x22, sizeof(ds5e::kSetupReportDescriptor), 0,         // HID 1.11
        7, 0x05, static_cast<uint8_t>(0x80u | kEpIn), 0x03, kEpInSize, 0, 8,              // interrupt IN, 8 ms
    };
    memcpy(c, config, sizeof(config));
}

void reply(ControlReply& r, const void* data, size_t length)
{
    r.kind = ControlReply::In;
    r.data = data;
    r.length = static_cast<uint16_t>(length);
}

bool descriptor(const Setup& s, ControlReply& r)
{
    if (s.bRequest != 0x06u || (s.bmRequestType != 0x80u && s.bmRequestType != 0x81u)) return false;
    const uint8_t type = static_cast<uint8_t>(s.wValue >> 8);
    const uint8_t index = static_cast<uint8_t>(s.wValue & 0xFFu);
    switch (type) {
    case 0x01u:
        reply(r, device_descriptor, sizeof(device_descriptor));
        return true;
    case 0x02u:
        reply(r, config_fs, sizeof(config_fs));
        return true;
    case 0x03u:
        switch (index) {
        case 0: reply(r, langids, sizeof(langids)); return true;
        case 1: reply(r, manufacturer_string, manufacturer_string[0]); return true;
        case 2: reply(r, product_string, product_string[0]); return true;
        case 3: reply(r, serial_string, serial_string[0]); return true;
        default: return false;
        }
    case 0x21u:
        if ((s.wIndex & 0xFFu) != kInterface) return false;
        reply(r, config_fs + kHidDescriptorAt, 9);
        return true;
    case 0x22u:
        if ((s.wIndex & 0xFFu) != kInterface) return false;
        reply(r, ds5e::kSetupReportDescriptor, sizeof(ds5e::kSetupReportDescriptor));
        return true;
    case kDebugDescriptorType:
        if (s.wIndex != kRebootMagic) return false;
        {
            static const uint8_t ack[2] = {2, kDebugDescriptorType};
            reply(r, ack, sizeof(ack));
            debug_reboot = true;
            return true;
        }
    default:
        return false;
    }
}

bool hid(const Setup& s, ControlReply& r)
{
    if ((s.bmRequestType & 0x7Fu) != 0x21u || (s.wIndex & 0xFFu) != kInterface) return false;
    const uint8_t type = static_cast<uint8_t>(s.wValue >> 8);
    const uint8_t id = static_cast<uint8_t>(s.wValue & 0xFFu);
    switch (s.bRequest) {
    case 0x01u: {  // GET_REPORT
        if (type != 3u) return false;
        const size_t n = board->get_report(id, reply_buffer, sizeof(reply_buffer));
        if (n == 0) return false;
        reply(r, reply_buffer, n);
        return true;
    }
    case 0x09u:  // SET_REPORT
        if (type != 3u || !board->accepts(id, s.wLength)) return false;
        r.kind = ControlReply::Out;
        r.length = s.wLength;
        r.defer_status = false;
        return true;
    case 0x0Au:  // SET_IDLE
        r.kind = ControlReply::Ack;
        return true;
    default:
        return false;
    }
}

void on_control(const Setup& s, ControlReply& r)
{
    if (descriptor(s, r) || hid(s, r)) return;
    r.kind = ControlReply::Stall;
}

void on_control_out(const Setup& s, const uint8_t* data, uint16_t length)
{
    if (s.bRequest == 0x09u && (s.bmRequestType & 0x7Fu) == 0x21u) {
        board->set_report(static_cast<uint8_t>(s.wValue & 0xFFu), data, length);
    }
}

void on_configured(uint8_t configuration)
{
    if (configuration != 0) {
        usbdev::configure_in(kEpIn, usbdev::Type::Interrupt, kEpInSize, nullptr);
    }
}

}  // namespace

void begin(const ds5e::SetupBoard::Identity& identity, const ds5e::BoardSetup& stored, uint32_t saves)
{
    board = new (board_storage) ds5e::SetupBoard(identity, stored, saves);
    debug_reboot = false;
    restart_seen = false;
    ready_reboot = Reboot::None;

    const uint8_t major = static_cast<uint8_t>(identity.firmware_version >> 16);
    const uint8_t minor = static_cast<uint8_t>(identity.firmware_version >> 8);
    const uint8_t device[18] = {
        18, 0x01, 0x00, 0x02, 0, 0, 0, 64,
        static_cast<uint8_t>(DS5E_SETUP_VID & 0xFFu), static_cast<uint8_t>(DS5E_SETUP_VID >> 8),
        static_cast<uint8_t>(DS5E_SETUP_PID & 0xFFu), static_cast<uint8_t>(DS5E_SETUP_PID >> 8),
        minor, major, 1, 2, 3, 1,
    };
    memcpy(device_descriptor, device, sizeof(device));
    build_config_fs(config_fs);
    build_string_descriptor(manufacturer_string, DS5E_SETUP_MANUFACTURER);
    build_string_descriptor(product_string, DS5E_SETUP_PRODUCT);
    char serial[17];
    snprintf(serial, sizeof(serial), "%08lX%08lX",
             static_cast<unsigned long>(identity.board_id >> 32),
             static_cast<unsigned long>(identity.board_id & 0xFFFFFFFFu));
    build_string_descriptor(serial_string, serial);

    const usbdev::Callbacks callbacks = {
        on_control,
        on_control_out,
        on_configured,
        nullptr,
    };
    usbdev::begin(callbacks);
    usbdev::attach();
}

void poll()
{
    if (!board) return;

    uint8_t                  record[ds5e::SetupRecord::kSize];
    ds5e::SetupBoard::Action action = ds5e::SetupBoard::Action::None;
    {
        UsbIrqLock lock;
        action = board->action();
        if (action == ds5e::SetupBoard::Action::Write) {
            memcpy(record, board->record(), sizeof(record));
        }
    }

    if (action == ds5e::SetupBoard::Action::Write) {
        const bool ok = storage::store(record);
        console::log("setup: %s", ok ? "written to flash" : "writing flash failed");
        UsbIrqLock lock;
        board->write_done(ok);
    } else if (action == ds5e::SetupBoard::Action::Reboot ||
               action == ds5e::SetupBoard::Action::Bootloader ||
               debug_reboot) {
        const uint32_t now_us = time_us_32();
        if (!restart_seen) {
            restart_seen = true;
            restart_seen_us = now_us;
        } else if (static_cast<uint32_t>(now_us - restart_seen_us) >= kRestartDelayUs) {
            ready_reboot = (action == ds5e::SetupBoard::Action::Reboot && !debug_reboot)
                               ? Reboot::Normal
                               : Reboot::Bootloader;
        }
    }

#if !defined(DS5E_RIGHT_LED)
    const uint32_t ms = to_ms_since_boot(get_absolute_time()) % 1000u;
    gpio_put(pins::kLedPin, (ms < 60u || (ms >= 200u && ms < 260u)) ? 1 : 0);
#endif
}

Reboot reboot_action()
{
    return ready_reboot;
}

void request_bootloader()
{
    debug_reboot = true;
}

}  // namespace setup_mode
