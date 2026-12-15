// Native RP2350 USB Full-Speed device driver with deferred EP0 control replies. MIT License.
#include "usb_device.h"

#include <string.h>

#include "hardware/irq.h"
#include "hardware/regs/resets.h"
#include "hardware/regs/usb.h"
#include "hardware/resets.h"
#include "hardware/structs/usb.h"
#include "hardware/structs/usb_dpram.h"
#include "hardware/sync.h"
#include "pico/time.h"

namespace usbdev {
namespace {

inline usb_hw_t* usb_set() { return reinterpret_cast<usb_hw_t*>(hw_set_alias_untyped(usb_hw)); }
inline usb_hw_t* usb_clear() { return reinterpret_cast<usb_hw_t*>(hw_clear_alias_untyped(usb_hw)); }
#define usb_hw_set usb_set()
#define usb_hw_clear usb_clear()

constexpr uint8_t  kMaxEp = 16;
constexpr uint8_t  kMaxInterfaces = 8;
constexpr size_t   kEp0Mps = 64;
constexpr size_t   kEventQueueSize = 32;

struct Endpoint {
    bool            configured = false;
    bool            busy = false;
    bool            halted = false;
    Type            type = Type::Interrupt;
    uint16_t        mps = 0;
    uint8_t         next_pid = 0;
    uint8_t*        dpram_buf = nullptr;
    InDoneCallback  in_cb = nullptr;
    OutDoneCallback out_cb = nullptr;
};

enum class Ep0Phase : uint8_t {
    Idle,
    DataIn,
    WaitStatusOut,
    DataOut,
    WaitDeferredOut,
    WaitStatusIn,
    WaitDeferredIn,
    SetAddressStatus,
};

Callbacks       cbs = {};
BusState        cur_bus_state = BusState::Detached;
uint8_t         cur_config = 0;
uint8_t         pending_addr = 0;
uint8_t         iface_alt[kMaxInterfaces] = {};
bool            remote_wakeup = false;
bool            pullup_on = false;

Endpoint ep_in[kMaxEp];
Endpoint ep_out[kMaxEp];
uint8_t* next_dpram = nullptr;

// EP0 state.
volatile uint32_t ep0_token = 0;
Ep0Phase          ep0_phase = Ep0Phase::Idle;
Setup             ep0_setup = {};
alignas(4) uint8_t ep0_buf[kMaxControl];
uint8_t           out_bounce[1024];
uint16_t          ep0_total = 0;
uint16_t          ep0_done = 0;
uint8_t           ep0_in_pid = 1;
uint8_t           ep0_out_pid = 1;
bool              ep0_need_zlp = false;
bool              ep0_defer_status = false;

// RP2350 USB DPRAM (0x50100000) is Device memory: unaligned LDR/STR from optimized memcpy/memset
// faults on Cortex-M33. Always access DPRAM via volatile byte loops so -O3 cannot emit memcpy.
void dpram_write(volatile uint8_t* dst, const uint8_t* src, size_t len)
{
    for (size_t i = 0; i < len; ++i) dst[i] = src[i];
}

void dpram_read(uint8_t* dst, const volatile uint8_t* src, size_t len)
{
    for (size_t i = 0; i < len; ++i) dst[i] = src[i];
}

void dpram_zero(volatile void* dst, size_t len)
{
    volatile uint8_t* p = reinterpret_cast<volatile uint8_t*>(dst);
    for (size_t i = 0; i < len; ++i) p[i] = 0;
}

// Event ring (IRQ producer -> main loop consumer).
Event            events[kEventQueueSize];
volatile uint8_t ev_head = 0;
volatile uint8_t ev_tail = 0;

class UsbIrqGuard {
public:
    UsbIrqGuard() : enabled_(irq_is_enabled(USBCTRL_IRQ))
    {
        if (enabled_) irq_set_enabled(USBCTRL_IRQ, false);
    }
    ~UsbIrqGuard()
    {
        if (enabled_) irq_set_enabled(USBCTRL_IRQ, true);
    }

private:
    bool enabled_;
};

// RP2350/RP2040 USB buffer control concurrent access requirement: write without AVAIL, wait >= 12 cycles, then set AVAIL.
inline void write_buf_ctrl(volatile uint32_t* reg, uint32_t val)
{
    if (val & USB_BUF_CTRL_AVAIL) {
        *reg = val & ~USB_BUF_CTRL_AVAIL;
        busy_wait_at_least_cycles(12);
    }
    *reg = val;
}

inline uint32_t dpram_offset(const uint8_t* ptr)
{
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ptr) - reinterpret_cast<uintptr_t>(usb_dpram));
}

void abort_ep0()
{
    uint32_t mask = 0;
    if (usb_dpram->ep_buf_ctrl[0].in & USB_BUF_CTRL_AVAIL) mask |= USB_EP_ABORT_EP0_IN_BITS;
    if (usb_dpram->ep_buf_ctrl[0].out & USB_BUF_CTRL_AVAIL) mask |= USB_EP_ABORT_EP0_OUT_BITS;
    if (mask) {
        usb_hw_set->abort = mask;
        for (int i = 0; i < 10000 && (usb_hw->abort_done & mask) != mask; ++i) {}
    }
    usb_dpram->ep_buf_ctrl[0].in = 0;
    usb_dpram->ep_buf_ctrl[0].out = 0;
    usb_hw_clear->ep_stall_arm = USB_EP_STALL_ARM_EP0_IN_BITS | USB_EP_STALL_ARM_EP0_OUT_BITS;
    if (mask) {
        usb_hw_clear->abort_done = mask;
        usb_hw_clear->abort = mask;
    }
}

void ep0_stall()
{
    ep0_phase = Ep0Phase::Idle;
    usb_hw_set->ep_stall_arm = USB_EP_STALL_ARM_EP0_IN_BITS | USB_EP_STALL_ARM_EP0_OUT_BITS;
    write_buf_ctrl(&usb_dpram->ep_buf_ctrl[0].in, USB_BUF_CTRL_STALL);
    write_buf_ctrl(&usb_dpram->ep_buf_ctrl[0].out, USB_BUF_CTRL_STALL);
}

void ep0_send_in_packet(const uint8_t* src, uint16_t len)
{
    if (len > 0 && src != nullptr) {
        dpram_write(usb_dpram->ep0_buf_a, src, len);
    }
    uint32_t ctrl = static_cast<uint32_t>(len) | USB_BUF_CTRL_FULL | USB_BUF_CTRL_AVAIL |
                    (ep0_in_pid ? USB_BUF_CTRL_DATA1_PID : USB_BUF_CTRL_DATA0_PID);
    ep0_in_pid ^= 1u;
    write_buf_ctrl(&usb_dpram->ep_buf_ctrl[0].in, ctrl);
}

void ep0_arm_out_packet(uint16_t max_len)
{
    if (max_len > kEp0Mps) max_len = kEp0Mps;
    uint32_t ctrl = static_cast<uint32_t>(max_len) | USB_BUF_CTRL_AVAIL |
                    (ep0_out_pid ? USB_BUF_CTRL_DATA1_PID : USB_BUF_CTRL_DATA0_PID);
    ep0_out_pid ^= 1u;
    write_buf_ctrl(&usb_dpram->ep_buf_ctrl[0].out, ctrl);
}

void ep0_start_in_data(const void* data, uint16_t len)
{
    uint16_t to_send = len;
    if (to_send > ep0_setup.wLength) to_send = ep0_setup.wLength;
    if (to_send > kMaxControl) to_send = kMaxControl;

    if (to_send > 0 && data != nullptr) {
        memcpy(ep0_buf, data, to_send);
    }
    ep0_total = to_send;
    ep0_done = 0;
    // USB 2.0 §8.5.3.2: send trailing ZLP if transfer is an exact multiple of 64 B and shorter than wLength.
    ep0_need_zlp = (to_send > 0) && ((to_send % kEp0Mps) == 0) && (to_send < ep0_setup.wLength);
    ep0_phase = Ep0Phase::DataIn;

    const uint16_t chunk = (to_send > kEp0Mps) ? kEp0Mps : to_send;
    ep0_done = chunk;
    ep0_send_in_packet(ep0_buf, chunk);
}

void ep0_start_status_in()
{
    ep0_in_pid = 1;
    ep0_phase = Ep0Phase::WaitStatusIn;
    ep0_send_in_packet(nullptr, 0);
}

void ep0_start_status_out()
{
    ep0_out_pid = 1;
    ep0_phase = Ep0Phase::WaitStatusOut;
    ep0_arm_out_packet(0);
}

void reset_non_control_endpoints()
{
    for (uint8_t ep = 1; ep < kMaxEp; ++ep) {
        usb_dpram->ep_ctrl[ep - 1].in = 0;
        usb_dpram->ep_ctrl[ep - 1].out = 0;
        usb_dpram->ep_buf_ctrl[ep].in = 0;
        usb_dpram->ep_buf_ctrl[ep].out = 0;
        ep_in[ep] = {};
        ep_out[ep] = {};
    }
    next_dpram = const_cast<uint8_t*>(usb_dpram->epx_data);
    memset(iface_alt, 0, sizeof(iface_alt));
}

uint8_t* alloc_dpram(uint16_t bytes)
{
    const uint16_t aligned = static_cast<uint16_t>((bytes + 63u) & ~63u);
    uint8_t*       end = const_cast<uint8_t*>(usb_dpram->epx_data) + sizeof(usb_dpram->epx_data);
    if (next_dpram + aligned > end) return nullptr;
    uint8_t* p = next_dpram;
    next_dpram += aligned;
    return p;
}

void handle_setup_packet()
{
    const volatile uint8_t* raw = usb_dpram->setup_packet;
    Setup                   s = {};
    s.bmRequestType = raw[0];
    s.bRequest = raw[1];
    s.wValue = static_cast<uint16_t>(raw[2] | (static_cast<uint16_t>(raw[3]) << 8));
    s.wIndex = static_cast<uint16_t>(raw[4] | (static_cast<uint16_t>(raw[5]) << 8));
    s.wLength = static_cast<uint16_t>(raw[6] | (static_cast<uint16_t>(raw[7]) << 8));

    abort_ep0();
    ep0_token = ep0_token + 1u;
    ep0_setup = s;
    ep0_phase = Ep0Phase::Idle;
    ep0_in_pid = 1;
    ep0_out_pid = 1;
    ep0_defer_status = false;

    const uint8_t req_type = s.bmRequestType & 0x60u;
    const uint8_t recip = s.bmRequestType & 0x1Fu;
    const bool    dir_in = (s.bmRequestType & 0x80u) != 0;

    if (req_type == 0x00u) {  // Standard USB request
        if (recip == 0x00u) {  // Device
            switch (s.bRequest) {
            case 0x05u:  // SET_ADDRESS
                pending_addr = static_cast<uint8_t>(s.wValue & 0x7Fu);
                ep0_phase = Ep0Phase::SetAddressStatus;
                ep0_send_in_packet(nullptr, 0);
                log_event(EvAddress, pending_addr);
                return;
            case 0x08u: {  // GET_CONFIGURATION
                const uint8_t cfg = cur_config;
                ep0_start_in_data(&cfg, 1);
                return;
            }
            case 0x09u: {  // SET_CONFIGURATION
                cur_config = static_cast<uint8_t>(s.wValue & 0xFFu);
                reset_non_control_endpoints();
                cur_bus_state = cur_config ? BusState::Configured : BusState::Addressed;
                if (cbs.configured) cbs.configured(cur_config);
                log_event(EvConfigured, cur_config);
                ep0_start_status_in();
                return;
            }
            case 0x00u: {  // GET_STATUS
                const uint16_t st = static_cast<uint16_t>(0x0001u | (remote_wakeup ? 0x0002u : 0u));
                ep0_start_in_data(&st, 2);
                return;
            }
            case 0x01u:  // CLEAR_FEATURE
                if (s.wValue == 1u) {
                    remote_wakeup = false;
                    ep0_start_status_in();
                    return;
                }
                break;
            case 0x03u:  // SET_FEATURE
                if (s.wValue == 1u) {
                    remote_wakeup = true;
                    ep0_start_status_in();
                    return;
                }
                break;
            default:
                break;
            }
        } else if (recip == 0x01u) {  // Interface
            const uint8_t itf = static_cast<uint8_t>(s.wIndex & 0xFFu);
            switch (s.bRequest) {
            case 0x00u: {  // GET_STATUS
                const uint16_t zero = 0;
                ep0_start_in_data(&zero, 2);
                return;
            }
            case 0x0Au: {  // GET_INTERFACE
                const uint8_t alt = (itf < kMaxInterfaces) ? iface_alt[itf] : 0u;
                ep0_start_in_data(&alt, 1);
                return;
            }
            case 0x0Bu: {  // SET_INTERFACE
                const uint8_t alt = static_cast<uint8_t>(s.wValue & 0xFFu);
                if (itf < kMaxInterfaces) iface_alt[itf] = alt;
                if (cbs.alternate) cbs.alternate(itf, alt);
                log_event(EvAlternate, itf, alt);
                ep0_start_status_in();
                return;
            }
            default:
                break;
            }
        } else if (recip == 0x02u) {  // Endpoint
            const uint8_t ep_addr = static_cast<uint8_t>(s.wIndex & 0xFFu);
            const uint8_t num = ep_addr & 0x0Fu;
            const bool    is_in = (ep_addr & 0x80u) != 0;
            Endpoint&     e = is_in ? ep_in[num] : ep_out[num];
            switch (s.bRequest) {
            case 0x00u: {  // GET_STATUS
                const uint16_t st = (num < kMaxEp && e.halted) ? 1u : 0u;
                ep0_start_in_data(&st, 2);
                return;
            }
            case 0x01u:  // CLEAR_FEATURE(ENDPOINT_HALT)
                if (s.wValue == 0u && num > 0 && num < kMaxEp) {
                    e.halted = false;
                    e.next_pid = 0;
                    volatile uint32_t* bc = is_in ? &usb_dpram->ep_buf_ctrl[num].in : &usb_dpram->ep_buf_ctrl[num].out;
                    *bc &= ~USB_BUF_CTRL_STALL;
                    ep0_start_status_in();
                    return;
                }
                break;
            case 0x03u:  // SET_FEATURE(ENDPOINT_HALT)
                if (s.wValue == 0u && num > 0 && num < kMaxEp) {
                    e.halted = true;
                    volatile uint32_t* bc = is_in ? &usb_dpram->ep_buf_ctrl[num].in : &usb_dpram->ep_buf_ctrl[num].out;
                    write_buf_ctrl(bc, USB_BUF_CTRL_STALL);
                    ep0_start_status_in();
                    return;
                }
                break;
            default:
                break;
            }
        }
    }

    // Hand GET_DESCRIPTOR, class requests (HID / Audio), and vendor requests to the application callback.
    ControlReply reply = {};
    if (cbs.control) {
        cbs.control(s, reply);
    }

    switch (reply.kind) {
    case ControlReply::In:
        ep0_start_in_data(reply.data, reply.length);
        return;
    case ControlReply::Ack:
        ep0_start_status_in();
        return;
    case ControlReply::Defer:
        ep0_phase = dir_in ? Ep0Phase::WaitDeferredIn : Ep0Phase::WaitDeferredOut;
        return;
    case ControlReply::Out: {
        uint16_t expect = reply.length;
        if (expect > s.wLength) expect = s.wLength;
        if (expect > kMaxControl) expect = kMaxControl;
        ep0_total = expect;
        ep0_done = 0;
        ep0_defer_status = reply.defer_status;
        if (expect == 0) {
            if (cbs.control_out) cbs.control_out(s, ep0_buf, 0);
            if (ep0_defer_status) ep0_phase = Ep0Phase::WaitDeferredOut;
            else ep0_start_status_in();
        } else {
            ep0_phase = Ep0Phase::DataOut;
            ep0_arm_out_packet(expect);
        }
        return;
    }
    case ControlReply::Stall:
    default:
        log_event(EvStall, s.bmRequestType, s.wValue,
                  static_cast<uint32_t>(s.bRequest) | (static_cast<uint32_t>(s.wIndex) << 8));
        ep0_stall();
        return;
    }
}

void handle_ep0_in_done()
{
    if (ep0_phase == Ep0Phase::SetAddressStatus) {
        usb_hw->dev_addr_ctrl = pending_addr;
        cur_bus_state = pending_addr ? BusState::Addressed : BusState::Attached;
        ep0_phase = Ep0Phase::Idle;
        return;
    }
    if (ep0_phase == Ep0Phase::WaitStatusIn) {
        ep0_phase = Ep0Phase::Idle;
        return;
    }
    if (ep0_phase == Ep0Phase::DataIn) {
        if (ep0_done < ep0_total) {
            const uint16_t rem = static_cast<uint16_t>(ep0_total - ep0_done);
            const uint16_t chunk = (rem > kEp0Mps) ? kEp0Mps : rem;
            const uint8_t* ptr = ep0_buf + ep0_done;
            ep0_done = static_cast<uint16_t>(ep0_done + chunk);
            ep0_send_in_packet(ptr, chunk);
        } else if (ep0_need_zlp) {
            ep0_need_zlp = false;
            ep0_send_in_packet(nullptr, 0);
        } else {
            ep0_start_status_out();
        }
    }
}

void handle_ep0_out_done()
{
    const uint32_t bc = usb_dpram->ep_buf_ctrl[0].out;
    const uint16_t got = static_cast<uint16_t>(bc & USB_BUF_CTRL_LEN_MASK);

    if (ep0_phase == Ep0Phase::WaitStatusOut) {
        ep0_phase = Ep0Phase::Idle;
        return;
    }
    if (ep0_phase == Ep0Phase::DataOut) {
        const uint16_t room = static_cast<uint16_t>(kMaxControl - ep0_done);
        const uint16_t copy_n = (got < room) ? got : room;
        if (copy_n > 0) {
            dpram_read(ep0_buf + ep0_done, usb_dpram->ep0_buf_a, copy_n);
            ep0_done = static_cast<uint16_t>(ep0_done + copy_n);
        }
        if (ep0_done >= ep0_total || got < kEp0Mps) {
            ep0_phase = ep0_defer_status ? Ep0Phase::WaitDeferredOut : Ep0Phase::Idle;
            if (cbs.control_out) {
                cbs.control_out(ep0_setup, ep0_buf, ep0_done);
            }
            if (!ep0_defer_status && ep0_phase == Ep0Phase::Idle) {
                ep0_start_status_in();
            }
        } else {
            ep0_arm_out_packet(static_cast<uint16_t>(ep0_total - ep0_done));
        }
    }
}

void handle_buff_status()
{
    uint32_t bits = usb_hw->buf_status;
    for (uint8_t idx = 0; bits != 0 && idx < 32u; ++idx) {
        const uint32_t bit = 1u << idx;
        if ((bits & bit) == 0) continue;
        usb_hw_clear->buf_status = bit;
        bits &= ~bit;

        const uint8_t ep = idx >> 1u;
        const bool    is_out = (idx & 1u) != 0;

        if (ep == 0) {
            if (is_out) handle_ep0_out_done();
            else handle_ep0_in_done();
            continue;
        }

        if (is_out) {
            Endpoint& e = ep_out[ep];
            if (!e.configured) continue;
            const uint16_t len = static_cast<uint16_t>(usb_dpram->ep_buf_ctrl[ep].out & USB_BUF_CTRL_LEN_MASK);
            e.busy = false;
            if (e.out_cb) {
                const uint16_t n = (len > sizeof(out_bounce)) ? static_cast<uint16_t>(sizeof(out_bounce)) : len;
                if (n > 0) dpram_read(out_bounce, e.dpram_buf, n);
                e.out_cb(ep, out_bounce, n);
            }
        } else {
            Endpoint& e = ep_in[ep];
            if (!e.configured) continue;
            e.busy = false;
            if (e.in_cb) e.in_cb(ep);
        }
    }
}

void usb_irq()
{
    const uint32_t status = usb_hw->ints;

    // Handle completed buffer transfers before SETUP packets so events stay ordered.
    if (status & USB_INTS_BUFF_STATUS_BITS) {
        handle_buff_status();
    }

    if (status & USB_INTS_SETUP_REQ_BITS) {
        handle_setup_packet();
        usb_hw_clear->sie_status = USB_SIE_STATUS_SETUP_REC_BITS;
    }

    if (status & USB_INTS_BUS_RESET_BITS) {
        usb_hw_clear->sie_status = USB_SIE_STATUS_BUS_RESET_BITS;
        usb_hw->dev_addr_ctrl = 0;
        pending_addr = 0;
        cur_config = 0;
        remote_wakeup = false;
        abort_ep0();
        ep0_token = ep0_token + 1u;
        ep0_phase = Ep0Phase::Idle;
        reset_non_control_endpoints();
        cur_bus_state = pullup_on ? BusState::Attached : BusState::Detached;
        if (cbs.configured) cbs.configured(0);
        log_event(EvReset);
    }

    if (status & USB_INTS_DEV_SUSPEND_BITS) {
        usb_hw_clear->sie_status = USB_SIE_STATUS_SUSPENDED_BITS;
        if (pullup_on) cur_bus_state = BusState::Suspended;
        log_event(EvSuspend);
    }

    if (status & USB_INTS_DEV_RESUME_FROM_HOST_BITS) {
        usb_hw_clear->sie_status = USB_SIE_STATUS_RESUME_BITS;
        if (pullup_on) {
            cur_bus_state = cur_config ? BusState::Configured
                                       : (usb_hw->dev_addr_ctrl ? BusState::Addressed : BusState::Attached);
        }
        log_event(EvResume);
    }
}

}  // namespace

void begin(const Callbacks& callbacks)
{
    cbs = callbacks;
    cur_bus_state = BusState::Detached;
    cur_config = 0;
    pending_addr = 0;
    pullup_on = false;
    ep0_phase = Ep0Phase::Idle;

    reset_block(RESETS_RESET_USBCTRL_BITS);
    unreset_block_wait(RESETS_RESET_USBCTRL_BITS);

    dpram_zero(usb_dpram, sizeof(*usb_dpram));
    reset_non_control_endpoints();

    usb_hw->muxing = USB_USB_MUXING_TO_PHY_BITS | USB_USB_MUXING_SOFTCON_BITS;
    usb_hw->pwr = USB_USB_PWR_VBUS_DETECT_BITS | USB_USB_PWR_VBUS_DETECT_OVERRIDE_EN_BITS;
    usb_hw->main_ctrl = USB_MAIN_CTRL_CONTROLLER_EN_BITS;
    usb_hw->sie_ctrl = USB_SIE_CTRL_EP0_INT_1BUF_BITS;
    usb_hw->inte = USB_INTS_BUFF_STATUS_BITS | USB_INTS_BUS_RESET_BITS | USB_INTS_SETUP_REQ_BITS |
                   USB_INTS_DEV_SUSPEND_BITS | USB_INTS_DEV_RESUME_FROM_HOST_BITS;

    irq_set_exclusive_handler(USBCTRL_IRQ, usb_irq);
    irq_set_enabled(USBCTRL_IRQ, true);
}

void attach()
{
    UsbIrqGuard guard;
    if (pullup_on) return;
    pullup_on = true;
    cur_bus_state = BusState::Attached;
    usb_hw_set->sie_ctrl = USB_SIE_CTRL_PULLUP_EN_BITS;
}

void detach()
{
    UsbIrqGuard guard;
    pullup_on = false;
    usb_hw_clear->sie_ctrl = USB_SIE_CTRL_PULLUP_EN_BITS;
    usb_hw->dev_addr_ctrl = 0;
    pending_addr = 0;
    cur_config = 0;
    abort_ep0();
    ep0_token = ep0_token + 1u;
    ep0_phase = Ep0Phase::Idle;
    reset_non_control_endpoints();
    cur_bus_state = BusState::Detached;
    if (cbs.configured) cbs.configured(0);
}

BusState bus_state()
{
    return cur_bus_state;
}

uint8_t configuration()
{
    return cur_config;
}

void configure_in(uint8_t ep, Type type, uint16_t max_packet, InDoneCallback cb)
{
    if (ep == 0 || ep >= kMaxEp) return;
    uint8_t* buf = alloc_dpram(max_packet);
    if (!buf) return;

    Endpoint& e = ep_in[ep];
    e.configured = true;
    e.busy = false;
    e.halted = false;
    e.type = type;
    e.mps = max_packet;
    e.next_pid = 0;
    e.dpram_buf = buf;
    e.in_cb = cb;

    usb_dpram->ep_buf_ctrl[ep].in = 0;
    usb_dpram->ep_ctrl[ep - 1].in = EP_CTRL_ENABLE_BITS | EP_CTRL_INTERRUPT_PER_BUFFER |
                                    (static_cast<uint32_t>(type) << EP_CTRL_BUFFER_TYPE_LSB) | dpram_offset(buf);
}

void configure_out(uint8_t ep, Type type, uint16_t max_packet, OutDoneCallback cb)
{
    if (ep == 0 || ep >= kMaxEp) return;
    uint8_t* buf = alloc_dpram(max_packet);
    if (!buf) return;

    Endpoint& e = ep_out[ep];
    e.configured = true;
    e.busy = false;
    e.halted = false;
    e.type = type;
    e.mps = max_packet;
    e.next_pid = 0;
    e.dpram_buf = buf;
    e.out_cb = cb;

    usb_dpram->ep_buf_ctrl[ep].out = 0;
    usb_dpram->ep_ctrl[ep - 1].out = EP_CTRL_ENABLE_BITS | EP_CTRL_INTERRUPT_PER_BUFFER |
                                     (static_cast<uint32_t>(type) << EP_CTRL_BUFFER_TYPE_LSB) | dpram_offset(buf);
}

void flush_in(uint8_t ep)
{
    if (ep == 0 || ep >= kMaxEp) return;
    UsbIrqGuard    guard;
    const uint32_t mask = 1u << (ep * 2u);
    const bool     active = (usb_dpram->ep_buf_ctrl[ep].in & USB_BUF_CTRL_AVAIL) != 0;
    if (active) {
        usb_hw_set->abort = mask;
        for (int i = 0; i < 10000 && (usb_hw->abort_done & mask) != mask; ++i) {}
    }
    usb_dpram->ep_buf_ctrl[ep].in = 0;
    usb_hw_clear->buf_status = mask;
    if (active) {
        usb_hw_clear->abort_done = mask;
        usb_hw_clear->abort = mask;
    }
    ep_in[ep].busy = false;
    ep_in[ep].next_pid = 0;
}

void flush_out(uint8_t ep)
{
    if (ep == 0 || ep >= kMaxEp) return;
    UsbIrqGuard    guard;
    const uint32_t mask = 1u << (ep * 2u + 1u);
    const bool     active = (usb_dpram->ep_buf_ctrl[ep].out & USB_BUF_CTRL_AVAIL) != 0;
    if (active) {
        usb_hw_set->abort = mask;
        for (int i = 0; i < 10000 && (usb_hw->abort_done & mask) != mask; ++i) {}
    }
    usb_dpram->ep_buf_ctrl[ep].out = 0;
    usb_hw_clear->buf_status = mask;
    if (active) {
        usb_hw_clear->abort_done = mask;
        usb_hw_clear->abort = mask;
    }
    ep_out[ep].busy = false;
    ep_out[ep].next_pid = 0;
}

bool transmit(uint8_t ep, const void* data, uint16_t length)
{
    if (ep == 0 || ep >= kMaxEp) return false;
    UsbIrqGuard guard;
    Endpoint&   e = ep_in[ep];
    if (!e.configured || e.busy || length > e.mps) return false;

    if (length > 0 && data != nullptr) {
        dpram_write(e.dpram_buf, reinterpret_cast<const uint8_t*>(data), length);
    }

    uint32_t pid_bit = USB_BUF_CTRL_DATA0_PID;
    if (e.type != Type::Isochronous) {
        pid_bit = e.next_pid ? USB_BUF_CTRL_DATA1_PID : USB_BUF_CTRL_DATA0_PID;
        e.next_pid ^= 1u;
    }

    e.busy = true;
    const uint32_t ctrl = static_cast<uint32_t>(length) | USB_BUF_CTRL_FULL | USB_BUF_CTRL_AVAIL | pid_bit;
    write_buf_ctrl(&usb_dpram->ep_buf_ctrl[ep].in, ctrl);
    return true;
}

bool receive(uint8_t ep, uint16_t max_length)
{
    if (ep == 0 || ep >= kMaxEp) return false;
    UsbIrqGuard guard;
    Endpoint&   e = ep_out[ep];
    if (!e.configured || e.busy || max_length > e.mps) return false;

    uint32_t pid_bit = USB_BUF_CTRL_DATA0_PID;
    if (e.type != Type::Isochronous) {
        pid_bit = e.next_pid ? USB_BUF_CTRL_DATA1_PID : USB_BUF_CTRL_DATA0_PID;
        e.next_pid ^= 1u;
    }

    e.busy = true;
    const uint32_t ctrl = static_cast<uint32_t>(max_length) | USB_BUF_CTRL_AVAIL | pid_bit;
    write_buf_ctrl(&usb_dpram->ep_buf_ctrl[ep].out, ctrl);
    return true;
}

bool in_busy(uint8_t ep)
{
    if (ep == 0 || ep >= kMaxEp) return false;
    return ep_in[ep].busy;
}

uint32_t control_token()
{
    return ep0_token;
}

bool complete_in(uint32_t token, const void* data, uint16_t length)
{
    UsbIrqGuard guard;
    if (token != ep0_token || ep0_phase != Ep0Phase::WaitDeferredIn) return false;
    ep0_start_in_data(data, length);
    return true;
}

bool complete_status(uint32_t token)
{
    UsbIrqGuard guard;
    if (token != ep0_token || ep0_phase != Ep0Phase::WaitDeferredOut) return false;
    ep0_start_status_in();
    return true;
}

bool stall_control(uint32_t token)
{
    UsbIrqGuard guard;
    if (token != ep0_token) return false;
    if (ep0_phase != Ep0Phase::WaitDeferredIn && ep0_phase != Ep0Phase::WaitDeferredOut) return false;
    ep0_stall();
    return true;
}

void log_event(uint8_t kind, uint8_t a, uint16_t b, uint32_t c)
{
    const uint8_t next = static_cast<uint8_t>((ev_head + 1u) % kEventQueueSize);
    if (next == ev_tail) return;
    events[ev_head] = {kind, a, b, c};
    ev_head = next;
}

bool pop_event(Event& e)
{
    UsbIrqGuard guard;
    if (ev_tail == ev_head) return false;
    e = events[ev_tail];
    ev_tail = static_cast<uint8_t>((ev_tail + 1u) % kEventQueueSize);
    return true;
}

}  // namespace usbdev
