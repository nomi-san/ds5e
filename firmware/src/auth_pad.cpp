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

// Split-isochronous transfer descriptor, EHCI 1.0 section 3.4: seven words for the controller.
struct alignas(32) Sitd {
    volatile uint32_t next;      // what the frame-list entry held before: the interrupt queue heads
    volatile uint32_t endpoint;  // direction (31), TT port (30:24), TT hub (22:16), endpoint (11:8), address
    volatile uint32_t masks;     // complete-split mask (15:8), start-split mask (7:0)
    volatile uint32_t state;     // ioc (31), page select (30), total bytes (25:16), status (7:0)
    volatile uint32_t page0;     // buffer and current offset
    volatile uint32_t page1;     // next 4 KiB page (31:12), transaction position (4:3), start-split count (2:0)
    volatile uint32_t back;      // back pointer: unused for OUT
    uint32_t          frame;     // software: the frame the packet is for
};
static_assert(sizeof(Sitd) == 32, "siTD layout");

constexpr uint32_t kMaxFrameList = 32;  // USBHost_t36's default periodic list
constexpr uint32_t kFrameMask = 0x7FF;  // FRINDEX counts 2048 frames
constexpr uint32_t kLinkTerminate = 1;
constexpr uint32_t kLinkSitd = 2u << 1;  // link pointer type 10b
constexpr uint32_t kSitdActive = 0x80;
constexpr uint32_t kSitdErrors = 0x7C;   // ERR, data buffer error, babble, transaction error, missed microframe
constexpr uint32_t kSplitBytes = 188;    // full-speed bytes a start-split carries
constexpr uint32_t kModeTrial = 16;      // packets that must all fail before Auto leaves a mode

// Masks the USB1 and USB2 interrupts for a scope: the speaker descriptors are filled from the USB1
// interrupt and taken out from the USB2 one.
class BothIrqMask {
public:
    BothIrqMask() : device_(NVIC_IS_ENABLED(IRQ_USB1)), host_(NVIC_IS_ENABLED(IRQ_USBHS))
    {
        NVIC_DISABLE_IRQ(IRQ_USB1);
        NVIC_DISABLE_IRQ(IRQ_USBHS);
    }
    ~BothIrqMask()
    {
        if (host_) NVIC_ENABLE_IRQ(IRQ_USBHS);
        if (device_) NVIC_ENABLE_IRQ(IRQ_USB1);
    }
    BothIrqMask(const BothIrqMask&) = delete;
    BothIrqMask& operator=(const BothIrqMask&) = delete;

private:
    bool device_;
    bool host_;
};

// Entries in the periodic frame list, from USBCMD's frame list size bits (FS_2 and FS_1).
uint32_t frame_list_entries()
{
    const uint32_t cmd = USB2_USBCMD;
    const uint32_t fs = (cmd >> 2) & 3;
    return (cmd & USB_USBCMD_FS_2) ? (64u >> fs) : (1024u >> fs);
}

volatile uint32_t* frame_list() { return reinterpret_cast<volatile uint32_t*>(USB2_PERIODICLISTBASE & 0xFFFFF000u); }

uint32_t frame_age(uint32_t now, uint32_t frame) { return (now - frame) & kFrameMask; }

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

    // The speaker stream. Everything below runs in the USB1 or USB2 interrupt, or in loop() with both
    // masked (BothIrqMask): the two interrupts share a priority, so neither runs inside the other.
    volatile uint32_t claims = 0;

    uint8_t speaker_interface() const { return speaker_ep_ ? speaker_interface_ : 0xFF; }
    bool speaker_ready() const { return linked_ && shared.claimed; }

    bool submit(uint32_t frame, const uint8_t* data, size_t length)
    {
        if (!speaker_ready() || length > speaker_max_) {
            ++stats_.refused;
            return false;
        }
        const uint32_t now = (USB2_FRINDEX >> 3) & kFrameMask;
        const uint32_t ahead = (frame - now) & kFrameMask;
        if (ahead < 2 || ahead >= list_size_) {
            ++stats_.refused;
            return false;
        }
        const uint32_t slot = frame & (list_size_ - 1);
        account(slot, now);
        Sitd& t = sitd_[slot];
        if (t.state & kSitdActive) {  // its last packet is still waiting for its frame: never overwrite
            ++stats_.refused;
            return false;
        }
        memcpy(sitd_buffer_[slot], data, length);
        const uint32_t address = reinterpret_cast<uint32_t>(sitd_buffer_[slot]);
        uint32_t page1 = (address + 4096) & 0xFFFFF000u;
        if (mode_ == SplitMode::Split) {
            // OUT data goes out in start-splits of up to 188 bytes, in consecutive microframes; the
            // transaction position starts at "begin" when there is more than one, else at "all".
            const uint32_t splits = length ? (length + kSplitBytes - 1) / kSplitBytes : 1;
            page1 |= (splits > 1 ? (1u << 3) : 0) | splits;
            t.masks = split_mask_;
        } else {
            t.masks = 0;
        }
        t.endpoint = endpoint_word_;
        t.page0 = address;
        t.page1 = page1;
        t.back = kLinkTerminate;
        t.frame = frame;
        __asm__ volatile("dsb" ::: "memory");
        t.state = (static_cast<uint32_t>(length) << 16) | kSitdActive;  // last: hands it over
        pending_[slot] = true;
        ++stats_.submitted;
        return true;
    }

    void sweep()
    {
        if (!linked_) return;
        const uint32_t now = (USB2_FRINDEX >> 3) & kFrameMask;
        for (uint32_t slot = 0; slot < list_size_; ++slot) account(slot, now);
    }

    void set_mode(SplitMode m)
    {
        requested_mode_ = m;
        const SplitMode use = m == SplitMode::Auto ? SplitMode::Split : m;
        if (use != mode_) ++stats_.mode_changes;
        mode_ = use;
        mode_ran_ = false;
        mode_failures_ = 0;
    }

    void stats(SpeakerStats& s) const
    {
        s = stats_;
        s.mode = static_cast<uint8_t>(mode_);
        s.endpoint = speaker_ep_;
        s.max_packet = speaker_max_;
        s.list_size = static_cast<uint16_t>(list_size_);
    }

protected:
    bool claim(Device_t* dev, int type, const uint8_t* descriptors, uint32_t len) override
    {
        if (type != 0 || dev->idVendor != kSony || dev->idProduct != kDualSense) return false;
        // The interrupt endpoints (0x84 IN, 0x03 OUT on a DualSense), from the configuration's
        // descriptors; the library reads bInterval per speed. Also the speaker's isochronous OUT
        // endpoint (0x01 in interface 1's alternate setting 1).
        uint8_t endpoint = 0, out_endpoint = 0;
        uint8_t interval = 0, out_interval = 0;
        uint16_t size = 0, out_size = 0;
        uint8_t interface = 0xFF;
        speaker_ep_ = 0;
        for (const uint8_t* p = descriptors; p + 2 <= descriptors + len && p[0] >= 2; p += p[0]) {
            if (p[1] == 4 && p[0] >= 9) interface = p[2];
            if (p[1] != 5 || p[0] < 7) continue;
            const uint16_t packet = static_cast<uint16_t>(p[4] | p[5] << 8);
            if ((p[3] & 0x03) == 1 && !(p[2] & 0x80) && !speaker_ep_) {
                speaker_ep_ = p[2] & 0x0F;
                speaker_max_ = packet & 0x7FF;
                speaker_interval_ = p[6];
                speaker_interface_ = interface;
                continue;
            }
            if ((p[3] & 0x03) != 3) continue;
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
        link_speaker(dev);  // after new_Pipe() put the interrupt queue heads into the frame list
        claims = claims + 1;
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
        // The library deletes the pipes after this returns, walking each frame-list entry as a chain
        // of queue heads: the descriptors leave the list first.
        unlink_speaker();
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

    // One inactive descriptor at the head of every frame-list entry, each linking on to what the
    // entry held. The library adds no periodic pipe while they are in: it only does for a newly
    // claimed device, and the single root port has none other than this pad.
    void link_speaker(const Device_t* dev)
    {
        linked_ = false;
        if (!speaker_ep_) return;
        const uint32_t entries = frame_list_entries();
        if (speaker_interval_ != 1 || speaker_max_ > kSpeakerPacketMax || entries > kMaxFrameList ||
            (entries & (entries - 1)) || dev->speed == 2) {
            ++stats_.refused;  // not the one-packet-a-frame, full-speed stream this is written for
            return;
        }
        endpoint_word_ = (static_cast<uint32_t>(dev->hub_port & 0x7F) << 24) |
                         (static_cast<uint32_t>(dev->hub_address & 0x7F) << 16) |
                         (static_cast<uint32_t>(speaker_ep_) << 8) | (dev->address & 0x7F);
        // Start-splits in microframes 1 to 3: after the interrupt endpoints' start-splits, which the
        // library puts in microframe 0 when nothing else is scheduled, and early enough for the
        // full-speed transaction to end well inside the frame.
        const uint32_t splits = (speaker_max_ + kSplitBytes - 1) / kSplitBytes;
        split_mask_ = ((1u << splits) - 1) << (splits <= 5 ? 1 : 0);
        list_size_ = entries;
        volatile uint32_t* list = frame_list();
        for (uint32_t i = 0; i < entries; ++i) {
            Sitd& t = sitd_[i];
            t.state = 0;
            t.endpoint = endpoint_word_;
            t.masks = 0;
            t.back = kLinkTerminate;
            pending_[i] = false;
            if ((list[i] & ~0x1Fu) == reinterpret_cast<uint32_t>(&t)) continue;  // still in: never a loop
            t.next = list[i];
            __asm__ volatile("dsb" ::: "memory");
            list[i] = reinterpret_cast<uint32_t>(&t) | kLinkSitd;
        }
        linked_ = true;
    }

    void unlink_speaker()
    {
        if (!linked_) return;
        linked_ = false;
        volatile uint32_t* list = frame_list();
        for (uint32_t i = 0; i < list_size_; ++i) {
            Sitd& t = sitd_[i];
            t.state = 0;
            if ((list[i] & ~0x1Fu) == reinterpret_cast<uint32_t>(&t)) list[i] = t.next;
            pending_[i] = false;
        }
    }

    // Counts the outcome of the slot's packet once its frame is over.
    void account(uint32_t slot, uint32_t now)
    {
        if (!pending_[slot]) return;
        Sitd& t = sitd_[slot];
        const uint32_t state = t.state;
        bool clean = false;
        if (state & kSitdActive) {
            const uint32_t age = frame_age(now, t.frame);
            if (age < 2 || age >= 1024) return;  // its frame is not over yet
            t.state = 0;  // the controller skipped it: keep it from running a list's length late
            ++stats_.not_run;
        } else if (state & kSitdErrors) {
            ++stats_.errors;
            stats_.last_error = static_cast<uint8_t>(state);
        } else {
            ++stats_.done;
            clean = true;
        }
        pending_[slot] = false;
        // Auto keeps the first mode a packet went out cleanly in; until then each 16 failures in a row
        // (skipped or with an error) try the other.
        if (clean) {
            mode_ran_ = true;
        } else if (requested_mode_ == SplitMode::Auto && !mode_ran_ && ++mode_failures_ >= kModeTrial) {
            mode_ = mode_ == SplitMode::Split ? SplitMode::Plain : SplitMode::Split;
            mode_failures_ = 0;
            ++stats_.mode_changes;
        }
    }

    bool         linked_ = false;
    uint8_t      speaker_ep_ = 0;
    uint8_t      speaker_interface_ = 0xFF;
    uint8_t      speaker_interval_ = 0;
    uint16_t     speaker_max_ = 0;
    uint32_t     endpoint_word_ = 0;
    uint32_t     split_mask_ = 0;
    uint32_t     list_size_ = 0;
    SplitMode    requested_mode_ = SplitMode::Auto;
    SplitMode    mode_ = SplitMode::Split;
    bool         mode_ran_ = false;  // a packet ran in the current mode
    uint32_t     mode_failures_ = 0;
    SpeakerStats stats_ = {};
    bool         pending_[kMaxFrameList] = {};
    Sitd         sitd_[kMaxFrameList];
    // 512-byte slots never cross a 4 KiB page, so the second page pointer is never used.
    uint8_t      sitd_buffer_[kMaxFrameList][kSpeakerPacketMax] __attribute__((aligned(512)));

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

uint32_t claims() { return driver.claims; }

uint8_t speaker_interface() { return driver.speaker_interface(); }

bool speaker_ready() { return driver.speaker_ready(); }

uint32_t frame_now(uint32_t* microframe)
{
    const uint32_t index = USB2_FRINDEX;
    if (microframe) *microframe = index & 7;
    return (index >> 3) & kFrameMask;
}

bool speaker_submit(uint32_t frame, const uint8_t* data, size_t length) { return driver.submit(frame, data, length); }

void speaker_sweep()
{
    BothIrqMask mask;
    driver.sweep();
}

void set_split_mode(SplitMode mode)
{
    BothIrqMask mask;
    driver.set_mode(mode);
}

void speaker_stats(SpeakerStats& stats)
{
    BothIrqMask mask;
    driver.stats(stats);
}

}  // namespace auth_pad
