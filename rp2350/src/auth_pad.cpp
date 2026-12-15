// USB host driver on Pico-PIO-USB (Core 1, GP12=D+, GP13=D-). MIT License.
//
// Core 1 owns all TinyUSB host (tuh_*) and PIO-USB state. A minimal custom class driver claims
// the gamepad's HID interface without issuing unsolicited SET_IDLE/SET_PROTOCOL requests, opens
// its interrupt IN/OUT endpoints directly, and continuously polls raw input reports.
// Core 0 exchanges control transfers, output reports, and input snapshots through lock-free
// atomic handoffs.
#include "auth_pad.h"

#include <atomic>
#include <string.h>

#include "board_pins.h"
#include "console.h"
#include "hardware/gpio.h"
#include "hardware/regs/resets.h"
#include "hardware/resets.h"
#include "pico/multicore.h"
#include "pico/time.h"
#include "pio_usb.h"
#include "tusb.h"
#include "host/usbh_pvt.h"

namespace auth_pad {
namespace {

enum class CtrlState : uint8_t { Idle, Requested, Running, Done, Failed };

// Pad state owned by Core 1 (published atomically for Core 0).
struct PadState {
    uint8_t  daddr = 0;
    uint8_t  itf_num = 0;
    uint8_t  ep_in = 0;
    uint8_t  ep_out = 0;
    uint16_t ep_in_mps = 0;
    uint16_t ep_out_mps = 0;
    uint16_t vid = 0;
    uint16_t pid = 0;
    bool     out_busy = false;
};

PadState pad = {};

alignas(4) uint8_t ep_in_buf[kInputSize];
alignas(4) uint8_t ep_out_buf[kInputSize];

// Lock-free Core 1 -> Core 0 latest input report (seqlock: odd = writer active).
std::atomic<uint32_t> input_seq{0};
uint8_t               shared_input[kInputSize];
size_t                shared_input_len = 0;
uint32_t              shared_input_us = 0;
std::atomic<uint32_t> shared_input_count{0};

// Presence and identity snapshots for Core 0.
std::atomic<bool>     shared_present{false};
std::atomic<uint16_t> shared_vid{0};
std::atomic<uint16_t> shared_pid{0};
std::atomic<uint8_t>  shared_itf{0};
std::atomic<uint8_t>  shared_ep_in{0};
std::atomic<uint8_t>  shared_ep_out{0};
std::atomic<uint32_t> shared_claims{0};
std::atomic<uint32_t> shared_out_count{0};

// Core 0 -> Core 1 control transfer handoff.
std::atomic<CtrlState> ctrl_state{CtrlState::Idle};
tusb_control_request_t ctrl_setup = {};
alignas(4) uint8_t     ctrl_buf[kMaxControl];
uint16_t               ctrl_actual_len = 0;
uint32_t               ctrl_started_us = 0;
uint8_t                ctrl_last_result = 0;

// Core 0 -> Core 1 interrupt OUT report handoff.
std::atomic<bool> out_req_pending{false};
uint8_t           out_req_buf[kInputSize];
size_t            out_req_len = 0;

// Core 0 logging state (only touched by Core 0 in poll()).
bool     core1_launched = false;
bool     logged_present = false;
uint32_t logged_claims = 0;
uint32_t last_stats_us = 0;
uint32_t last_stats_in = 0;

bool arm_input_xfer()
{
    if (!pad.daddr || !pad.ep_in) return false;
    if (!usbh_edpt_claim(pad.daddr, pad.ep_in)) return false;
    if (!usbh_edpt_xfer(pad.daddr, pad.ep_in, ep_in_buf, pad.ep_in_mps)) {
        usbh_edpt_release(pad.daddr, pad.ep_in);
        return false;
    }
    return true;
}

void publish_input(const uint8_t* data, size_t len, uint32_t now_us)
{
    if (len > kInputSize) len = kInputSize;
    const uint32_t seq = input_seq.load(std::memory_order_relaxed);
    input_seq.store(seq + 1u, std::memory_order_release);
    memcpy(shared_input, data, len);
    shared_input_len = len;
    shared_input_us = now_us;
    input_seq.store(seq + 2u, std::memory_order_release);
    shared_input_count.fetch_add(1u, std::memory_order_release);
}

void ctrl_complete_cb(tuh_xfer_t* xfer)
{
    if (ctrl_state.load(std::memory_order_acquire) != CtrlState::Running) return;
    ctrl_last_result = static_cast<uint8_t>(xfer->result);
    if (xfer->result == XFER_RESULT_SUCCESS) {
        const uint32_t n = xfer->actual_len;
        ctrl_actual_len = static_cast<uint16_t>(n > kMaxControl ? kMaxControl : n);
        ctrl_state.store(CtrlState::Done, std::memory_order_release);
    } else {
        ctrl_actual_len = 0;
        ctrl_state.store(CtrlState::Failed, std::memory_order_release);
    }
}

//--------------------------------------------------------------------
// TinyUSB custom host class driver (Core 1 only)
//--------------------------------------------------------------------

bool pad_drv_init(void)
{
    pad = {};
    return true;
}

bool pad_drv_deinit(void)
{
    pad = {};
    return true;
}

bool pad_drv_open(uint8_t rhport, uint8_t dev_addr, tusb_desc_interface_t const* itf_desc, uint16_t max_len)
{
    (void)rhport;
    if (itf_desc->bInterfaceClass != TUSB_CLASS_HID) return false;
    if (pad.daddr != 0 && pad.daddr != dev_addr) return false;

    uint8_t const* p = reinterpret_cast<uint8_t const*>(itf_desc);
    uint8_t const* end = p + max_len;
    p = tu_desc_next(p);

    uint8_t  found_in = 0;
    uint8_t  found_out = 0;
    uint16_t in_mps = 0;
    uint16_t out_mps = 0;

    while (p < end && tu_desc_len(p) > 0) {
        if (tu_desc_type(p) == TUSB_DESC_INTERFACE) break;
        if (tu_desc_type(p) == TUSB_DESC_ENDPOINT) {
            auto const* ep = reinterpret_cast<tusb_desc_endpoint_t const*>(p);
            if (ep->bmAttributes.xfer == TUSB_XFER_INTERRUPT) {
                const uint16_t mps = tu_edpt_packet_size(ep);
                if (tu_edpt_dir(ep->bEndpointAddress) == TUSB_DIR_IN && !found_in) {
                    if (!tuh_edpt_open(dev_addr, ep)) return false;
                    found_in = ep->bEndpointAddress;
                    in_mps = mps > kInputSize ? kInputSize : mps;
                } else if (tu_edpt_dir(ep->bEndpointAddress) == TUSB_DIR_OUT && !found_out) {
                    if (!tuh_edpt_open(dev_addr, ep)) return false;
                    found_out = ep->bEndpointAddress;
                    out_mps = mps > kInputSize ? kInputSize : mps;
                }
            }
        }
        p = tu_desc_next(p);
    }

    if (!found_in) return false;

    uint16_t v = 0;
    uint16_t pr = 0;
    tuh_vid_pid_get(dev_addr, &v, &pr);

    pad.daddr = dev_addr;
    pad.itf_num = itf_desc->bInterfaceNumber;
    pad.ep_in = found_in;
    pad.ep_out = found_out;
    pad.ep_in_mps = in_mps;
    pad.ep_out_mps = out_mps;
    pad.vid = v;
    pad.pid = pr;
    pad.out_busy = false;
    return true;
}

bool pad_drv_set_config(uint8_t dev_addr, uint8_t itf_num)
{
    if (dev_addr != pad.daddr || itf_num != pad.itf_num) return false;

    shared_vid.store(pad.vid, std::memory_order_relaxed);
    shared_pid.store(pad.pid, std::memory_order_relaxed);
    shared_itf.store(pad.itf_num, std::memory_order_relaxed);
    shared_ep_in.store(pad.ep_in, std::memory_order_relaxed);
    shared_ep_out.store(pad.ep_out, std::memory_order_relaxed);
    shared_input_count.store(0, std::memory_order_relaxed);
    shared_out_count.store(0, std::memory_order_relaxed);
    shared_claims.fetch_add(1u, std::memory_order_release);
    shared_present.store(true, std::memory_order_release);

    arm_input_xfer();
    usbh_driver_set_config_complete(dev_addr, itf_num);
    return true;
}

bool pad_drv_xfer_cb(uint8_t dev_addr, uint8_t ep_addr, xfer_result_t result, uint32_t xferred_bytes)
{
    if (dev_addr != pad.daddr) return false;

    if (ep_addr == pad.ep_in) {
        if (result == XFER_RESULT_SUCCESS && xferred_bytes > 0) {
            publish_input(ep_in_buf, xferred_bytes, time_us_32());
        }
        arm_input_xfer();
        return true;
    }

    if (ep_addr == pad.ep_out) {
        pad.out_busy = false;
        if (result == XFER_RESULT_SUCCESS) {
            shared_out_count.fetch_add(1u, std::memory_order_release);
        }
        return true;
    }

    return false;
}

void pad_drv_close(uint8_t dev_addr)
{
    if (dev_addr != pad.daddr) return;
    shared_present.store(false, std::memory_order_release);
    pad = {};
    out_req_pending.store(false, std::memory_order_release);

    const CtrlState cs = ctrl_state.load(std::memory_order_acquire);
    if (cs == CtrlState::Requested || cs == CtrlState::Running) {
        ctrl_actual_len = 0;
        ctrl_state.store(CtrlState::Failed, std::memory_order_release);
    }
}

const usbh_class_driver_t kPadClassDriver = {
    "ds5e_pad",
    pad_drv_init,
    pad_drv_deinit,
    pad_drv_open,
    pad_drv_set_config,
    pad_drv_xfer_cb,
    pad_drv_close,
};

void core1_host_main()
{
    sleep_ms(10);

    pio_usb_configuration_t pio_cfg = PIO_USB_DEFAULT_CONFIG;
    pio_cfg.pin_dp = pins::kUsbHostDpPin;
    pio_cfg.pinout = PIO_USB_PINOUT_DPDM;
    tuh_configure(1, TUH_CFGID_RPI_PIO_USB_CONFIGURATION, &pio_cfg);

    tuh_init(1);

    while (true) {
        tuh_task();

        // Dispatch pending control transfer from Core 0.
        if (ctrl_state.load(std::memory_order_acquire) == CtrlState::Requested) {
            if (!pad.daddr || !tuh_mounted(pad.daddr)) {
                ctrl_actual_len = 0;
                ctrl_state.store(CtrlState::Failed, std::memory_order_release);
            } else {
                ctrl_state.store(CtrlState::Running, std::memory_order_release);
                tuh_xfer_t xfer = {};
                xfer.daddr = pad.daddr;
                xfer.ep_addr = 0;
                xfer.setup = &ctrl_setup;
                xfer.buffer = ctrl_setup.wLength ? ctrl_buf : nullptr;
                xfer.complete_cb = ctrl_complete_cb;
                xfer.user_data = 0;
                if (!tuh_control_xfer(&xfer)) {
                    ctrl_actual_len = 0;
                    ctrl_state.store(CtrlState::Failed, std::memory_order_release);
                }
            }
        }

        // Dispatch pending interrupt OUT report from Core 0.
        if (out_req_pending.load(std::memory_order_acquire) && pad.daddr && pad.ep_out && !pad.out_busy) {
            const size_t len = out_req_len > pad.ep_out_mps ? pad.ep_out_mps : out_req_len;
            memcpy(ep_out_buf, out_req_buf, len);
            out_req_pending.store(false, std::memory_order_release);
            if (usbh_edpt_claim(pad.daddr, pad.ep_out)) {
                pad.out_busy = true;
                if (!usbh_edpt_xfer(pad.daddr, pad.ep_out, ep_out_buf, static_cast<uint16_t>(len))) {
                    usbh_edpt_release(pad.daddr, pad.ep_out);
                    pad.out_busy = false;
                }
            }
        }
    }
}

}  // namespace

void begin()
{
    if (core1_launched) return;
    console::log("pad: starting PIO-USB host on GP%u(D+)/GP%u(D-) on core 1",
                 pins::kUsbHostDpPin, pins::kUsbHostDmPin);
    multicore_reset_core1();
    multicore_launch_core1(core1_host_main);
    core1_launched = true;
    last_stats_us = time_us_32();
}

void stop()
{
    if (!core1_launched) return;
    multicore_reset_core1();
    // Halt PIO-USB state machines and DMA channels so setup-mode flash writes and reboots are clean.
    const uint32_t mask = RESETS_RESET_PIO0_BITS | RESETS_RESET_PIO1_BITS | RESETS_RESET_DMA_BITS;
    reset_block(mask);
    unreset_block_wait(mask);
    core1_launched = false;
    shared_present.store(false, std::memory_order_release);
}

void poll()
{
    const uint32_t now_us = time_us_32();
    const bool     p = shared_present.load(std::memory_order_acquire);
    const uint32_t c = shared_claims.load(std::memory_order_acquire);

    if (p && (!logged_present || c != logged_claims)) {
        logged_present = true;
        logged_claims = c;
        last_stats_us = now_us;
        last_stats_in = shared_input_count.load(std::memory_order_relaxed);
        console::log("pad: attached %04x:%04x if=%u ep_in=0x%02x ep_out=0x%02x (claim #%lu)",
                     shared_vid.load(std::memory_order_relaxed),
                     shared_pid.load(std::memory_order_relaxed),
                     shared_itf.load(std::memory_order_relaxed),
                     shared_ep_in.load(std::memory_order_relaxed),
                     shared_ep_out.load(std::memory_order_relaxed),
                     static_cast<unsigned long>(c));
    } else if (!p && logged_present) {
        logged_present = false;
        console::log("pad: detached");
    }

    // Timeout guard for stalled/unresponsive control transfers.
    const CtrlState cs = ctrl_state.load(std::memory_order_acquire);
    if ((cs == CtrlState::Requested || cs == CtrlState::Running) &&
        static_cast<uint32_t>(now_us - ctrl_started_us) > kControlTimeoutMs * 1000u) {
        ctrl_actual_len = 0;
        ctrl_state.store(CtrlState::Failed, std::memory_order_release);
        console::log("pad: control transfer timed out");
    }

    // Periodic input rate summary every 10 s while attached.
    if (p && static_cast<uint32_t>(now_us - last_stats_us) >= 10'000'000u) {
        const uint32_t dt_ms = static_cast<uint32_t>(now_us - last_stats_us) / 1000u;
        const uint32_t cur_in = shared_input_count.load(std::memory_order_relaxed);
        const uint32_t delta = cur_in - last_stats_in;
        last_stats_us = now_us;
        last_stats_in = cur_in;
        const uint32_t hz = dt_ms ? (delta * 1000u) / dt_ms : 0u;
        console::log("pad: in=%lu (%lu/s) out=%lu",
                     static_cast<unsigned long>(cur_in),
                     static_cast<unsigned long>(hz),
                     static_cast<unsigned long>(shared_out_count.load(std::memory_order_relaxed)));
    }
}

bool present() { return shared_present.load(std::memory_order_acquire); }
uint16_t vid() { return shared_vid.load(std::memory_order_relaxed); }
uint16_t pid() { return shared_pid.load(std::memory_order_relaxed); }
uint8_t hid_interface() { return shared_itf.load(std::memory_order_relaxed); }
uint8_t ep_in() { return shared_ep_in.load(std::memory_order_relaxed); }
uint8_t ep_out() { return shared_ep_out.load(std::memory_order_relaxed); }
uint32_t claims() { return shared_claims.load(std::memory_order_acquire); }

bool start_control(const Setup& setup, const uint8_t* out)
{
    if (!present() || setup.wLength > kMaxControl) return false;
    if (ctrl_state.load(std::memory_order_acquire) != CtrlState::Idle) return false;

    const bool host_to_dev = (setup.bmRequestType & 0x80u) == 0;
    if (host_to_dev && setup.wLength > 0) {
        if (!out) return false;
        memcpy(ctrl_buf, out, setup.wLength);
    }

    ctrl_setup.bmRequestType = setup.bmRequestType;
    ctrl_setup.bRequest = setup.bRequest;
    ctrl_setup.wValue = setup.wValue;
    ctrl_setup.wIndex = setup.wIndex;
    ctrl_setup.wLength = setup.wLength;
    ctrl_actual_len = 0;
    ctrl_started_us = time_us_32();
    ctrl_state.store(CtrlState::Requested, std::memory_order_release);
    return true;
}

Status control_status(const uint8_t*& data, uint16_t& length)
{
    data = nullptr;
    length = 0;
    const CtrlState cs = ctrl_state.load(std::memory_order_acquire);
    if (cs == CtrlState::Idle) return Status::Idle;
    if (cs == CtrlState::Requested || cs == CtrlState::Running) return Status::Pending;
    if (cs == CtrlState::Done) {
        data = ctrl_buf;
        length = ctrl_actual_len;
        ctrl_state.store(CtrlState::Idle, std::memory_order_release);
        return Status::Done;
    }
    ctrl_state.store(CtrlState::Idle, std::memory_order_release);
    return Status::Failed;
}

uint32_t input_count()
{
    return shared_input_count.load(std::memory_order_acquire);
}

uint32_t input_age_us()
{
    uint32_t ts = 0;
    for (int tries = 0; tries < 8; ++tries) {
        const uint32_t s1 = input_seq.load(std::memory_order_acquire);
        if (s1 == 0) return 0xFFFFFFFFu;
        if (s1 & 1u) continue;
        ts = shared_input_us;
        const uint32_t s2 = input_seq.load(std::memory_order_acquire);
        if (s1 == s2) return static_cast<uint32_t>(time_us_32() - ts);
    }
    return 0xFFFFFFFFu;
}

bool latest_input(uint8_t report[kInputSize], size_t& length)
{
    for (int tries = 0; tries < 8; ++tries) {
        const uint32_t s1 = input_seq.load(std::memory_order_acquire);
        if (s1 == 0) return false;
        if (s1 & 1u) continue;
        const size_t n = shared_input_len;
        memcpy(report, shared_input, n);
        const uint32_t s2 = input_seq.load(std::memory_order_acquire);
        if (s1 == s2) {
            length = n;
            return true;
        }
    }
    return false;
}

bool newer_input(uint32_t& last, uint8_t report[kInputSize], size_t& length, uint32_t& skipped)
{
    const uint32_t cur = shared_input_count.load(std::memory_order_acquire);
    if (cur == 0 || cur == last) return false;
    if (!latest_input(report, length)) return false;
    const uint32_t delta = cur - last;
    skipped = (last == 0 || delta == 0) ? 0u : (delta - 1u);
    last = cur;
    return true;
}

bool send_output(const uint8_t* report, size_t length)
{
    if (!present() || !ep_out() || !report || length == 0 || length > kInputSize) return false;
    if (out_req_pending.load(std::memory_order_acquire)) return false;
    memcpy(out_req_buf, report, length);
    out_req_len = length;
    out_req_pending.store(true, std::memory_order_release);
    return true;
}

uint32_t output_count()
{
    return shared_out_count.load(std::memory_order_acquire);
}

}  // namespace auth_pad

extern "C" usbh_class_driver_t const* usbh_app_driver_get_cb(uint8_t* driver_count)
{
    *driver_count = 1;
    return &auth_pad::kPadClassDriver;
}
