// The auth pad on USB2. MIT License.
#include "auth_pad.h"

#include <Arduino.h>
#include <USBHost_t36.h>
#include <string.h>

#include "console.h"

namespace auth_pad {
namespace {

constexpr uint16_t kSony = 0x054C;
constexpr uint16_t kDualSense = 0x0CE6;
constexpr uint32_t kHostPower = 1u << 26;  // GPIO8: GPIO_EMC_40, the switch for the host port's 5 V

// Everything the USB2 interrupt and loop() share; loop() reads it with IRQ_USBHS masked.
struct Shared {
    volatile bool     claimed = false;
    volatile bool     high_speed = false;
    volatile Status   control = Status::Idle;
    volatile uint32_t inputs = 0;
    volatile uint32_t outputs = 0;
    volatile uint32_t input_at_us = 0;
    volatile uint16_t input_length = 0;
    uint8_t           input[kInputSize] = {};
    // How the pad came and went, for the log.
    volatile uint32_t claimed_ms = 0;
    volatile uint32_t gone_ms = 0;
    volatile uint32_t gone_inputs = 0;
    volatile uint32_t gone_portsc = 0;
    volatile uint32_t gone_phy = 0;
};

void (*volatile input_listener)() = nullptr;

class PadDriver : public USBDriver {
public:
    PadDriver()
    {
        contribute_Pipes(pipes_, sizeof pipes_ / sizeof pipes_[0]);
        contribute_Transfers(transfers_, sizeof transfers_ / sizeof transfers_[0]);
        driver_ready_for_device(this);
    }

    Shared shared;

    // From loop(), with IRQ_USBHS masked by the caller.
    bool start(const Setup& s, const uint8_t* out)
    {
        const bool to_device = !(s.bmRequestType & 0x80);
        // Only once the last result was taken (control_status), so that no caller gets another's.
        if (!shared.claimed || !device || shared.control != Status::Idle || s.wLength > kMaxControl ||
            (to_device && s.wLength && !out))
            return false;
        mk_setup(setup_, s.bmRequestType, s.bRequest, s.wValue, s.wIndex, s.wLength);
        if (to_device && s.wLength) memcpy(buffer_, out, s.wLength);
        shared.control = Status::Pending;
        started_ms_ = millis();
        if (queue_Control_Transfer(device, &setup_, s.wLength ? buffer_ : nullptr, this)) return true;
        shared.control = Status::Idle;
        return false;
    }

    // From loop(), with IRQ_USBHS masked by the caller.
    bool send(const uint8_t* report, size_t length)
    {
        if (!shared.claimed || !out_pipe_ || out_busy_ || length > kInputSize) return false;
        memcpy(out_buffer_, report, length);
        out_busy_ = true;
        if (queue_Data_Transfer(out_pipe_, out_buffer_, static_cast<uint32_t>(length), this)) return true;
        out_busy_ = false;
        return false;
    }

    uint32_t started_ms() const { return started_ms_; }
    const uint8_t* buffer() const { return buffer_; }
    uint16_t length() const { return static_cast<uint16_t>(setup_.wLength); }

protected:
    bool claim(Device_t* dev, int type, const uint8_t* descriptors, uint32_t len) override
    {
        if (type != 0 || dev->idVendor != kSony || dev->idProduct != kDualSense) return false;
        // The interrupt endpoints (0x84 IN, 0x03 OUT on a DualSense), from the configuration's
        // descriptors; the library reads bInterval per speed.
        uint8_t endpoint = 0, out_endpoint = 0;
        uint8_t interval = 0, out_interval = 0;
        uint16_t size = 0, out_size = 0;
        for (const uint8_t* p = descriptors; p + 2 <= descriptors + len && p[0] >= 2; p += p[0]) {
            if (p[1] != 5 || p[0] < 7 || (p[3] & 0x03) != 3) continue;
            const uint16_t packet = static_cast<uint16_t>(p[4] | p[5] << 8);
            if ((p[2] & 0x80) && !endpoint) {
                endpoint = p[2] & 0x0F;
                size = packet;
                interval = p[6];
            } else if (!(p[2] & 0x80) && !out_endpoint) {
                out_endpoint = p[2] & 0x0F;
                out_size = packet;
                out_interval = p[6];
            }
        }
        if (!endpoint || !size || size > kInputSize) return false;
        in_pipe_ = new_Pipe(dev, 3, endpoint, 1, size, interval);
        if (!in_pipe_) return false;
        in_pipe_->callback_function = in_callback;
        in_size_ = size;
        out_pipe_ = nullptr;
        out_busy_ = false;
        if (out_endpoint && out_size && out_size <= kInputSize) {
            out_pipe_ = new_Pipe(dev, 3, out_endpoint, 0, out_size, out_interval);
            if (out_pipe_) out_pipe_->callback_function = out_callback;
        }
        shared.outputs = 0;
        shared.inputs = 0;
        shared.input_length = 0;
        shared.high_speed = dev->speed == 2;
        shared.claimed_ms = millis();
        shared.claimed = true;
        queue_Data_Transfer(in_pipe_, in_buffer_, in_size_, this);
        return true;
    }

    void control(const Transfer_t* transfer) override
    {
        // Ours, unless it timed out meanwhile and another request took its place.
        if (shared.control != Status::Pending || transfer->setup.word1 != setup_.word1 ||
            transfer->setup.word2 != setup_.word2)
            return;
        shared.control = Status::Done;
    }

    void disconnect() override
    {
        shared.gone_ms = millis();
        shared.gone_inputs = shared.inputs;
        shared.gone_portsc = USB2_PORTSC1;
        shared.gone_phy = USBPHY2_STATUS;
        shared.claimed = false;
        in_pipe_ = nullptr;
        out_pipe_ = nullptr;
        out_busy_ = false;
        if (shared.control == Status::Pending) shared.control = Status::Failed;
    }

private:
    static void in_callback(const Transfer_t* transfer)
    {
        if (transfer->driver) static_cast<PadDriver*>(transfer->driver)->in_done(transfer);
    }

    static void out_callback(const Transfer_t* transfer)
    {
        if (transfer->driver) static_cast<PadDriver*>(transfer->driver)->out_done();
    }

    void out_done()
    {
        out_busy_ = false;
        shared.outputs = shared.outputs + 1;
    }

    void in_done(const Transfer_t* transfer)
    {
        const uint32_t remaining = (transfer->qtd.token >> 16) & 0x7FFF;
        const uint32_t length = transfer->length > remaining ? transfer->length - remaining : 0;
        memcpy(shared.input, in_buffer_, length);
        shared.input_length = static_cast<uint16_t>(length);
        shared.input_at_us = micros();
        shared.inputs = shared.inputs + 1;
        if (in_pipe_) queue_Data_Transfer(in_pipe_, in_buffer_, in_size_, this);
        if (input_listener) input_listener();
    }

    // Enumeration takes one pipe from this pool for the device's endpoint 0, the driver two.
    Pipe_t        pipes_[4] __attribute__((aligned(32)));
    Transfer_t    transfers_[12] __attribute__((aligned(32)));
    Pipe_t*       in_pipe_ = nullptr;
    uint16_t      in_size_ = 0;
    uint8_t       in_buffer_[kInputSize] __attribute__((aligned(32)));
    Pipe_t*       out_pipe_ = nullptr;
    volatile bool out_busy_ = false;
    uint8_t       out_buffer_[kInputSize] __attribute__((aligned(32)));
    setup_t    setup_ = {};
    uint8_t    buffer_[kMaxControl] __attribute__((aligned(32)));
    uint32_t   started_ms_ = 0;
};

USBHost   host;
PadDriver driver;
bool      announced = false;
uint32_t  logged_port = 0xFFFFFFFF;
uint32_t  logged_at_ms = 0;
uint32_t  attaches = 0;  // connect events while no pad is claimed
uint32_t  logged_attaches = 0;
bool      was_connected = false;

// What the host port looks like while no pad is claimed: EHCI PORTSC (connect, enabled,
// over-current, line state, power, speed), the board's 5 V switch (kHostPower), and
// how often something attached. At most a line a second when it changes, else one every 10 s. A
// high-speed device that attaches as "low speed" with the line idling at K has D+ and D- swapped.
void log_port()
{
    constexpr uint32_t kShown = 0x0C001C15;  // PSPD, PP, LS, OCA, PE, CCS
    const uint32_t portsc = USB2_PORTSC1;
    const bool connected = (portsc & 1u) != 0;
    if (connected && !was_connected) ++attaches;
    was_connected = connected;
    const uint32_t since = millis() - logged_at_ms;
    const bool changed = (portsc & kShown) != logged_port || attaches != logged_attaches;
    if (since < 1000 || (!changed && since < 10'000)) return;
    static const char* const kLine[] = {"SE0", "K", "J", "SE1"};
    static const char* const kSpeed[] = {"full", "low", "high", "?"};
    console::log("pad: none; host port %08lX: power %s, %s, %s%s, line %s, %s speed; 5 V switch %s; %lu attaches",
                 static_cast<unsigned long>(portsc), (portsc & (1u << 12)) ? "on" : "off",
                 connected ? "connected" : "nothing connected", (portsc & (1u << 2)) ? "enabled" : "disabled",
                 (portsc & (1u << 4)) ? ", OVER-CURRENT" : "", kLine[(portsc >> 10) & 3],
                 kSpeed[(portsc >> 26) & 3], (GPIO8_DR & kHostPower) ? "on" : "off",
                 static_cast<unsigned long>(attaches));
    logged_port = portsc & kShown;
    logged_attaches = attaches;
    logged_at_ms = millis();
}

// Masks the USB2 interrupt for a scope, restoring it as it was.
class HostIrqMask {
public:
    HostIrqMask() : was_enabled_(NVIC_IS_ENABLED(IRQ_USBHS)) { NVIC_DISABLE_IRQ(IRQ_USBHS); }
    ~HostIrqMask()
    {
        if (was_enabled_) NVIC_ENABLE_IRQ(IRQ_USBHS);
    }

private:
    bool was_enabled_;
};

uint32_t status_logged_ms = 0;
uint32_t status_logs = 0;

// What the pad's newest input report says about its power. Byte 53 of a USB input report holds the
// battery level (0 to 10) in its low 4 bits and the charging state in its high 4 (0 on battery,
// 1 charging, 2 full).
void describe_power(char* out, size_t size)
{
    uint8_t power = 0;
    bool have = false;
    {
        HostIrqMask mask;
        if (driver.shared.inputs && driver.shared.input_length > 53) {
            power = driver.shared.input[53];
            have = true;
        }
    }
    if (have) {
        snprintf(out, size, "battery %u/10, charging state %u", power & 0x0Fu, power >> 4);
    } else {
        snprintf(out, size, "no input report");
    }
}

// While the pad is claimed: its input reports so far and its power, 1 s after the claim and then
// every 60 s.
void log_status()
{
    if (millis() - status_logged_ms < (status_logs ? 60'000u : 1'000u)) return;
    char power[40];
    describe_power(power, sizeof power);
    console::log("pad: %lu input reports; %s", static_cast<unsigned long>(driver.shared.inputs), power);
    status_logged_ms = millis();
    ++status_logs;
}

}  // namespace

void begin()
{
    host.begin();
    // Full speed only (PORTSC1 PFSC: no high-speed chirp). With the board's Ethernet running, the pad's
    // 480 Mbit/s link tripped the PHY's high-speed disconnect detector within 0.2 s, and with the
    // detector off stopped soon after the link came up (2026-12-13). 12 Mbit/s signalling has far more
    // margin, and the pad's job, authentication, needs only short transfers. Written without the
    // change bits, which a 1 would clear.
    USB2_PORTSC1 = (USB2_PORTSC1 & ~(USB_PORTSC1_CSC | USB_PORTSC1_PEC | USB_PORTSC1_OCC)) | USB_PORTSC1_PFSC;
}

void poll()
{
    host.Task();
    bool claimed;
    {
        HostIrqMask mask;
        claimed = driver.shared.claimed;
        if (driver.shared.control == Status::Pending && millis() - driver.started_ms() > kControlTimeoutMs)
            driver.shared.control = Status::Failed;
    }
    if (claimed != announced) {
        announced = claimed;
        if (claimed) {
            console::log("pad: DualSense %04X:%04X on the host port, %s speed", kSony, kDualSense,
                         driver.shared.high_speed ? "high" : "full");
            status_logged_ms = millis();
            status_logs = 0;
        } else {
            Shared& s = driver.shared;
            char power[40];
            describe_power(power, sizeof power);
            console::log("pad: gone %lu ms after its claim, %lu input reports (%s); port %08lX, PHY %08lX",
                         static_cast<unsigned long>(s.gone_ms - s.claimed_ms),
                         static_cast<unsigned long>(s.gone_inputs), power,
                         static_cast<unsigned long>(s.gone_portsc), static_cast<unsigned long>(s.gone_phy));
        }
    }
    if (claimed) {
        log_status();
    } else {
        log_port();
    }
}

void stop()
{
    USB2_USBCMD &= ~USB_USBCMD_RS;
    const uint32_t start = micros();
    while (!(USB2_USBSTS & USB_USBSTS_HCH) && micros() - start < 2000) {
    }
    USB2_USBCMD = USB_USBCMD_RST;
    GPIO8_DR_CLEAR = kHostPower;
}

bool present() { return driver.shared.claimed; }

bool high_speed() { return driver.shared.high_speed; }

bool start_control(const Setup& setup, const uint8_t* out)
{
    HostIrqMask mask;
    return driver.start(setup, out);
}

Status control_status(const uint8_t*& data, uint16_t& length)
{
    HostIrqMask mask;
    const Status s = driver.shared.control;
    if (s == Status::Done || s == Status::Failed) {
        driver.shared.control = Status::Idle;
        data = driver.buffer();
        length = s == Status::Done ? driver.length() : 0;
    }
    return s;
}

uint32_t input_count() { return driver.shared.inputs; }

uint32_t input_age_us() { return micros() - driver.shared.input_at_us; }

bool send_output(const uint8_t* report, size_t length)
{
    HostIrqMask mask;
    return driver.send(report, length);
}

uint32_t output_count() { return driver.shared.outputs; }

bool latest_input(uint8_t report[kInputSize], size_t& length)
{
    HostIrqMask mask;
    if (!driver.shared.inputs) return false;
    length = driver.shared.input_length;
    memcpy(report, driver.shared.input, length);
    return true;
}

bool newer_input(uint32_t& last, uint8_t report[kInputSize], size_t& length, uint32_t& skipped)
{
    HostIrqMask mask;
    const uint32_t count = driver.shared.inputs;
    if (!count || count == last) return false;
    skipped = last && count > last ? count - last - 1 : 0;  // a pad that came back counts from 1
    length = driver.shared.input_length;
    memcpy(report, driver.shared.input, length);
    last = count;
    return true;
}

void set_input_listener(void (*listener)()) { input_listener = listener; }

}  // namespace auth_pad
