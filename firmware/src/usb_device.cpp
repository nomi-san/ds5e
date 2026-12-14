// USB device driver for the Teensy 4.1's USB1 port. MIT License. See usb_device.h.
#include "usb_device.h"

#include <Arduino.h>
#include <string.h>

namespace usbdev {
namespace {

// Device queue head (dQH): 48 bytes for the controller, 16 for software.
struct QueueHead {
    volatile uint32_t config;
    volatile uint32_t current;
    volatile uint32_t next;
    volatile uint32_t token;
    volatile uint32_t pointer[5];
    uint32_t          reserved;
    volatile uint32_t setup0;
    volatile uint32_t setup1;
    Transfer*         first;
    Transfer*         last;
    TransferCallback  callback;
    uint32_t          unused;
};
static_assert(sizeof(QueueHead) == 64, "dQH layout");
static_assert(sizeof(Transfer) == 32, "dTD layout");

constexpr uint32_t kEndpoints = 8;
constexpr uint32_t kEp0MaxPacket = 64;
constexpr uint32_t kTokenActive = 1u << 7;
constexpr uint32_t kTokenIoc = 1u << 15;
constexpr uint32_t kTerminate = 1;
constexpr uint32_t kQhInterruptOnSetup = 1u << 15;
constexpr uint32_t kQhNoZeroLengthTermination = 1u << 29;
constexpr uint32_t kQhMultOne = 1u << 30;

// Even entries receive (OUT), odd entries transmit (IN). Placed in DTCM by the core's linker script.
QueueHead queue[kEndpoints * 2] __attribute__((section(".endpoint_queue"), aligned(4096), used));

Transfer ep0_data;
Transfer ep0_status;
uint8_t  ep0_buffer[512] __attribute__((aligned(32)));
Setup    ep0_pending;         // request whose OUT data stage is in flight
uint32_t ep0_pending_length;
uint32_t ep0_notify;          // ENDPTCOMPLETE bit that ends the pending OUT request
volatile uint32_t control_seq;       // numbers the control requests (control_token())
volatile bool     control_deferred;  // the current request waits for complete_*() or stall_control()
Setup             deferred_setup;
uint32_t notify_mask;         // endpoints with completion callbacks
volatile uint8_t current_configuration;
volatile bool    on_bus;  // the pull-up is on: begin() and attach() until detach()
uint8_t  alt_setting[16];
Callbacks cb;

Event events[64];
volatile uint8_t event_head;
volatile uint8_t event_tail;

volatile uint32_t& endpoint_control(uint8_t ep) { return *(&USB1_ENDPTCTRL0 + ep); }

void stall_ep0() { USB1_ENDPTCTRL0 = USB_ENDPTCTRL_TXS | USB_ENDPTCTRL_RXS; }

// Control read: data stage IN (zero-length if empty), then a zero-length OUT status stage.
void ep0_transmit(const void* data, uint32_t length)
{
    prepare(&ep0_data, data, length);
    queue[1].next = reinterpret_cast<uint32_t>(&ep0_data);
    queue[1].token = 0;
    USB1_ENDPTPRIME |= 1u << 16;
    while (USB1_ENDPTPRIME) {}

    ep0_status.next = kTerminate;
    ep0_status.token = kTokenActive;
    ep0_status.pointer[0] = 0;
    queue[0].next = reinterpret_cast<uint32_t>(&ep0_status);
    queue[0].token = 0;
    USB1_ENDPTCOMPLETE = (1u << 0) | (1u << 16);
    USB1_ENDPTPRIME |= 1u << 0;
    ep0_notify = 0;
    while (USB1_ENDPTPRIME) {}
}

// Control write or no-data request: optional OUT data stage, then a zero-length IN status stage.
// With notify, completion of the status stage reports the received data.
void ep0_receive(void* data, uint32_t length, bool notify)
{
    if (length > 0) {
        prepare(&ep0_data, data, length);
        queue[0].next = reinterpret_cast<uint32_t>(&ep0_data);
        queue[0].token = 0;
        USB1_ENDPTPRIME |= 1u << 0;
        while (USB1_ENDPTPRIME) {}
    }
    ep0_status.next = kTerminate;
    ep0_status.token = kTokenActive | (notify ? kTokenIoc : 0);
    ep0_status.pointer[0] = 0;
    queue[1].next = reinterpret_cast<uint32_t>(&ep0_status);
    queue[1].token = 0;
    USB1_ENDPTCOMPLETE = (1u << 0) | (1u << 16);
    USB1_ENDPTPRIME |= 1u << 16;
    ep0_notify = notify ? (1u << 16) : 0;
    while (USB1_ENDPTPRIME) {}
}

void ep0_ack() { ep0_receive(nullptr, 0, false); }

// Control write whose status stage waits: only the OUT data stage, reported when it completes.
void ep0_receive_data(void* data, uint32_t length)
{
    prepare(&ep0_data, data, length);
    ep0_data.token |= kTokenIoc;
    queue[0].next = reinterpret_cast<uint32_t>(&ep0_data);
    queue[0].token = 0;
    USB1_ENDPTCOMPLETE = (1u << 0) | (1u << 16);
    USB1_ENDPTPRIME |= 1u << 0;
    ep0_notify = 1u << 0;
    while (USB1_ENDPTPRIME) {}
}

void ep0_complete()
{
    const uint32_t got = ep0_pending_length - remaining(&ep0_data);
    if (cb.control_out) cb.control_out(ep0_pending, ep0_buffer, static_cast<uint16_t>(got));
}

void reset_endpoints()
{
    for (uint32_t i = 2; i < kEndpoints * 2; ++i) {
        queue[i].first = nullptr;
        queue[i].last = nullptr;
    }
    for (uint8_t ep = 1; ep < kEndpoints; ++ep) endpoint_control(ep) = 0;
    notify_mask = 0;
    memset(alt_setting, 0, sizeof alt_setting);
}

uint32_t clamp_length(uint32_t n, uint16_t wLength)
{
    if (n > wLength) n = wLength;
    if (n > sizeof ep0_buffer) n = sizeof ep0_buffer;
    return n;
}

void handle_setup(const Setup& s)
{
    const uint16_t request = static_cast<uint16_t>(s.bRequest << 8) | s.bmRequestType;
    switch (request) {
    case 0x0500:  // SET_ADDRESS: takes effect once the status stage completes (USBADRA)
        ep0_ack();
        USB1_DEVICEADDR = USB_DEVICEADDR_USBADR(s.wValue) | USB_DEVICEADDR_USBADRA;
        log_event(EvAddress, static_cast<uint8_t>(s.wValue));
        return;
    case 0x0900:  // SET_CONFIGURATION
        if (s.wValue > 1) break;
        reset_endpoints();
        current_configuration = static_cast<uint8_t>(s.wValue);
        if (cb.configured) cb.configured(current_configuration);
        ep0_ack();
        log_event(EvConfigured, current_configuration);
        return;
    case 0x0880:  // GET_CONFIGURATION
        ep0_buffer[0] = current_configuration;
        ep0_transmit(ep0_buffer, clamp_length(1, s.wLength));
        return;
    case 0x0080:  // GET_STATUS (device): self-powered, as the configuration descriptor says
        ep0_buffer[0] = 1;
        ep0_buffer[1] = 0;
        ep0_transmit(ep0_buffer, clamp_length(2, s.wLength));
        return;
    case 0x0081:  // GET_STATUS (interface)
        ep0_buffer[0] = 0;
        ep0_buffer[1] = 0;
        ep0_transmit(ep0_buffer, clamp_length(2, s.wLength));
        return;
    case 0x0082: {  // GET_STATUS (endpoint): halt bit
        const uint8_t ep = s.wIndex & 0x7F;
        if (ep >= kEndpoints) break;
        const uint32_t ctrl = endpoint_control(ep);
        const bool halted = (s.wIndex & 0x80) ? (ctrl & USB_ENDPTCTRL_TXS) : (ctrl & USB_ENDPTCTRL_RXS);
        ep0_buffer[0] = halted ? 1 : 0;
        ep0_buffer[1] = 0;
        ep0_transmit(ep0_buffer, clamp_length(2, s.wLength));
        return;
    }
    case 0x0302:    // SET_FEATURE (endpoint halt)
    case 0x0102: {  // CLEAR_FEATURE (endpoint halt); clearing also resets the data toggle
        const uint8_t ep = s.wIndex & 0x7F;
        if (ep >= kEndpoints || s.wValue != 0) break;
        const bool in = s.wIndex & 0x80;
        const uint32_t stall = in ? USB_ENDPTCTRL_TXS : USB_ENDPTCTRL_RXS;
        volatile uint32_t& ctrl = endpoint_control(ep);
        if (s.bRequest == 0x03) {
            ctrl |= stall;
        } else {
            ctrl = (ctrl & ~stall) | (in ? USB_ENDPTCTRL_TXR : USB_ENDPTCTRL_RXR);
        }
        ep0_ack();
        return;
    }
    case 0x0B01: {  // SET_INTERFACE
        const uint8_t itf = s.wIndex & 0xFF;
        if (itf >= sizeof alt_setting) break;
        alt_setting[itf] = static_cast<uint8_t>(s.wValue);
        if (cb.alternate) cb.alternate(itf, alt_setting[itf]);
        ep0_ack();
        log_event(EvAlternate, itf, s.wValue);
        return;
    }
    case 0x0A81: {  // GET_INTERFACE
        const uint8_t itf = s.wIndex & 0xFF;
        if (itf >= sizeof alt_setting) break;
        ep0_buffer[0] = alt_setting[itf];
        ep0_transmit(ep0_buffer, clamp_length(1, s.wLength));
        return;
    }
    default: {
        ControlReply reply;
        cb.control(s, reply);
        switch (reply.kind) {
        case ControlReply::In: {
            const uint32_t n = clamp_length(reply.length, s.wLength);
            if (n) memcpy(ep0_buffer, reply.data, n);
            ep0_transmit(ep0_buffer, n);
            return;
        }
        case ControlReply::Out:
            ep0_pending = s;
            ep0_pending_length = s.wLength < sizeof ep0_buffer ? s.wLength : sizeof ep0_buffer;
            if (reply.defer_status && ep0_pending_length) {
                deferred_setup = s;
                control_deferred = true;
                ep0_receive_data(ep0_buffer, ep0_pending_length);
            } else {
                ep0_receive(ep0_buffer, ep0_pending_length, true);
            }
            return;
        case ControlReply::Ack:
            ep0_ack();
            return;
        case ControlReply::Defer:
            deferred_setup = s;
            control_deferred = true;
            return;
        case ControlReply::Stall:
            break;
        }
        break;
    }
    }
    stall_ep0();
    log_event(EvStall, s.bmRequestType, s.bRequest, (static_cast<uint32_t>(s.wValue) << 16) | s.wIndex);
}

void run_callbacks(QueueHead& q)
{
    Transfer* first = q.first;
    if (!first) return;
    // Retired transfers come first; stop at the first one still active.
    uint32_t count = 0;
    Transfer* t = first;
    for (;;) {
        if (t->token & kTokenActive) {
            q.first = t;
            break;
        }
        ++count;
        t = reinterpret_cast<Transfer*>(t->next);
        if (reinterpret_cast<uint32_t>(t) == kTerminate) {
            q.first = nullptr;
            q.last = nullptr;
            break;
        }
    }
    while (count--) {
        Transfer* next = reinterpret_cast<Transfer*>(first->next);
        q.callback(first);
        first = next;
    }
}

void isr()
{
    const uint32_t status = USB1_USBSTS;
    USB1_USBSTS = status;

    if (status & USB_USBSTS_UI) {
        uint32_t setup_status = USB1_ENDPTSETUPSTAT;
        while (setup_status) {
            USB1_ENDPTSETUPSTAT = setup_status;
            uint32_t w1, w2;
            do {  // the setup tripwire guards against a new SETUP overwriting the buffer mid-read
                USB1_USBCMD |= USB_USBCMD_SUTW;
                w1 = queue[0].setup0;
                w2 = queue[0].setup1;
            } while (!(USB1_USBCMD & USB_USBCMD_SUTW));
            USB1_USBCMD &= ~USB_USBCMD_SUTW;
            USB1_ENDPTFLUSH = (1u << 16) | (1u << 0);
            while (USB1_ENDPTFLUSH & ((1u << 16) | (1u << 0))) {}
            ep0_notify = 0;
            control_seq = control_seq + 1;
            control_deferred = false;
            Setup s;
            s.bmRequestType = w1 & 0xFF;
            s.bRequest = (w1 >> 8) & 0xFF;
            s.wValue = w1 >> 16;
            s.wIndex = w2 & 0xFFFF;
            s.wLength = w2 >> 16;
            handle_setup(s);
            setup_status = USB1_ENDPTSETUPSTAT;
        }
        uint32_t complete = USB1_ENDPTCOMPLETE;
        if (complete) {
            USB1_ENDPTCOMPLETE = complete;
            if (complete & ep0_notify) {
                ep0_notify = 0;
                ep0_complete();
            }
            complete &= notify_mask;
            for (uint32_t tx = complete >> 16; tx; tx &= tx - 1) run_callbacks(queue[__builtin_ctz(tx) * 2 + 1]);
            for (uint32_t rx = complete & 0xFFFF; rx; rx &= rx - 1) run_callbacks(queue[__builtin_ctz(rx) * 2]);
        }
    }
    if (status & USB_USBSTS_URI) {  // bus reset
        USB1_ENDPTSETUPSTAT = USB1_ENDPTSETUPSTAT;
        USB1_ENDPTCOMPLETE = USB1_ENDPTCOMPLETE;
        while (USB1_ENDPTPRIME) {}
        USB1_ENDPTFLUSH = 0xFFFFFFFF;
        current_configuration = 0;
        control_seq = control_seq + 1;
        control_deferred = false;
        reset_endpoints();
        log_event(EvReset);
    }
    if (status & USB_USBSTS_SLI) log_event(EvSuspend);
}

void configure(uint8_t ep, bool in, Type type, uint16_t max_packet, TransferCallback callback)
{
    if (ep == 0 || ep >= kEndpoints) return;
    QueueHead& q = queue[ep * 2 + (in ? 1 : 0)];
    memset(&q, 0, sizeof q);
    q.config = (static_cast<uint32_t>(max_packet) << 16)
               | (type == Type::Isochronous ? kQhMultOne : kQhNoZeroLengthTermination);
    q.next = kTerminate;
    q.callback = callback;
    const uint32_t bit = in ? (1u << (ep + 16)) : (1u << ep);
    notify_mask = callback ? (notify_mask | bit) : (notify_mask & ~bit);

    // An unused direction must not stay of control type: make it a disabled bulk endpoint.
    uint32_t v = endpoint_control(ep);
    const uint8_t t = static_cast<uint8_t>(type);
    if (in) {
        v = (v & 0x0000FFFF) | USB_ENDPTCTRL_TXE | USB_ENDPTCTRL_TXR | USB_ENDPTCTRL_TXT(t);
        if (!(v & USB_ENDPTCTRL_RXE)) v = (v & 0xFFFF0000) | USB_ENDPTCTRL_RXT(2);
    } else {
        v = (v & 0xFFFF0000) | USB_ENDPTCTRL_RXE | USB_ENDPTCTRL_RXR | USB_ENDPTCTRL_RXT(t);
        if (!(v & USB_ENDPTCTRL_TXE)) v = (v & 0x0000FFFF) | USB_ENDPTCTRL_TXT(2);
    }
    endpoint_control(ep) = v;
}

void flush(uint8_t ep, bool in)
{
    if (ep == 0 || ep >= kEndpoints) return;
    const uint32_t mask = in ? (1u << (ep + 16)) : (1u << ep);
    do {
        USB1_ENDPTFLUSH = mask;
        while (USB1_ENDPTFLUSH & mask) {}
    } while (USB1_ENDPTSTATUS & mask);
    QueueHead& q = queue[ep * 2 + (in ? 1 : 0)];
    q.first = nullptr;
    q.last = nullptr;
    q.next = kTerminate;
    q.token = 0;
}

// Appends a transfer to an endpoint's list ("Executing a transfer descriptor", RT1060 manual).
void schedule(QueueHead& q, uint32_t mask, Transfer* t)
{
    if (q.callback) t->token |= kTokenIoc;
    __disable_irq();
    Transfer* last = q.last;
    bool prime = true;
    if (last) {
        last->next = reinterpret_cast<uint32_t>(t);
        if (USB1_ENDPTPRIME & mask) {
            prime = false;  // the controller will pick up the new link itself
        } else {
            uint32_t endpoint_status;
            const uint32_t start = ARM_DWT_CYCCNT;
            do {
                USB1_USBCMD |= USB_USBCMD_ATDTW;
                endpoint_status = USB1_ENDPTSTATUS;
            } while (!(USB1_USBCMD & USB_USBCMD_ATDTW) && (ARM_DWT_CYCCNT - start < 2400));
            if (endpoint_status & mask) prime = false;  // still running: it follows the link
        }
    } else {
        q.first = t;
    }
    if (prime) {
        q.next = reinterpret_cast<uint32_t>(t);
        q.token = 0;
        USB1_ENDPTPRIME |= mask;
    }
    q.last = t;
    __enable_irq();
}

}  // namespace

void begin(const Callbacks& callbacks)
{
    cb = callbacks;
    PMU_REG_3P0 = PMU_REG_3P0_OUTPUT_TRG(0x0F) | PMU_REG_3P0_BO_OFFSET(6) | PMU_REG_3P0_ENABLE_LINREG;
    CCM_CCGR6 |= CCM_CCGR6_USBOH3(CCM_CCGR_ON);
    USB1_BURSTSIZE = 0x0404;

    // The bootloader may leave the controller running: start from a clean slate.
    if ((USBPHY1_PWD & (USBPHY_PWD_RXPWDRX | USBPHY_PWD_RXPWDDIFF | USBPHY_PWD_RXPWD1PT1
                        | USBPHY_PWD_RXPWDENV | USBPHY_PWD_TXPWDV2I | USBPHY_PWD_TXPWDIBIAS
                        | USBPHY_PWD_TXPWDFS))
        || (USB1_USBMODE & USB_USBMODE_CM_MASK)) {
        USBPHY1_CTRL_SET = USBPHY_CTRL_SFTRST;
        USB1_USBCMD |= USB_USBCMD_RST;
        while (USB1_USBCMD & USB_USBCMD_RST) {}
        NVIC_CLEAR_PENDING(IRQ_USB1);
        USBPHY1_CTRL_CLR = USBPHY_CTRL_SFTRST;
        delay(25);
    }
    USBPHY1_CTRL_CLR = USBPHY_CTRL_CLKGATE;
    USBPHY1_PWD = 0;

    USB1_USBMODE = USB_USBMODE_CM(2) | USB_USBMODE_SLOM;  // device mode, setup lockouts off
    memset(queue, 0, sizeof queue);
    // A control OUT ends at wLength. Waiting for a zero-length packet after a full
    // 64-byte packet would keep the data stage pending and block the deferred status.
    queue[0].config = (kEp0MaxPacket << 16) | kQhInterruptOnSetup | kQhNoZeroLengthTermination;
    queue[1].config = (kEp0MaxPacket << 16);
    USB1_ENDPOINTLISTADDR = reinterpret_cast<uint32_t>(&queue);
    USB1_USBINTR = USB_USBINTR_UE | USB_USBINTR_UEE | USB_USBINTR_URE | USB_USBINTR_SLE;
    attachInterruptVector(IRQ_USB1, &isr);
    NVIC_ENABLE_IRQ(IRQ_USB1);
    USB1_USBCMD = USB_USBCMD_RS;  // run: the pull-up connects the device
    on_bus = true;
}

bool high_speed() { return USB1_PORTSC1 & USB_PORTSC1_HSP; }

uint8_t configuration() { return current_configuration; }

void detach()
{
    NVIC_DISABLE_IRQ(IRQ_USB1);
    USB1_USBCMD &= ~USB_USBCMD_RS;  // in device mode the run bit holds the pull-up
    on_bus = false;
    USB1_ENDPTSETUPSTAT = USB1_ENDPTSETUPSTAT;
    USB1_ENDPTCOMPLETE = USB1_ENDPTCOMPLETE;
    USB1_ENDPTFLUSH = 0xFFFFFFFF;
    current_configuration = 0;
    control_seq = control_seq + 1;  // a deferred answer now finds the host gone
    control_deferred = false;
    ep0_notify = 0;
    reset_endpoints();
    NVIC_ENABLE_IRQ(IRQ_USB1);
}

void attach()
{
    USB1_USBCMD |= USB_USBCMD_RS;
    on_bus = true;
}

BusState bus_state()
{
    if (!on_bus) return BusState::Detached;
    if (USB1_PORTSC1 & USB_PORTSC1_SUSP) return BusState::Suspended;
    if (current_configuration) return BusState::Configured;
    if (USB1_DEVICEADDR >> 25) return BusState::Addressed;
    return BusState::Attached;
}

void configure_in(uint8_t ep, Type type, uint16_t max_packet, TransferCallback callback)
{
    configure(ep, true, type, max_packet, callback);
}

void configure_out(uint8_t ep, Type type, uint16_t max_packet, TransferCallback callback)
{
    configure(ep, false, type, max_packet, callback);
}

void flush_in(uint8_t ep) { flush(ep, true); }

void flush_out(uint8_t ep) { flush(ep, false); }

void prepare(Transfer* t, const void* data, uint32_t length, uint32_t param)
{
    const uint32_t addr = reinterpret_cast<uint32_t>(data);
    t->next = kTerminate;
    t->token = (length << 16) | kTokenActive;
    t->pointer[0] = addr;
    t->pointer[1] = addr + 4096;
    t->pointer[2] = addr + 8192;
    t->pointer[3] = addr + 12288;
    t->pointer[4] = addr + 16384;
    t->param = param;
}

void transmit(uint8_t ep, Transfer* t)
{
    if (ep == 0 || ep >= kEndpoints) return;
    schedule(queue[ep * 2 + 1], 1u << (ep + 16), t);
}

void receive(uint8_t ep, Transfer* t)
{
    if (ep == 0 || ep >= kEndpoints) return;
    schedule(queue[ep * 2], 1u << ep, t);
}

uint32_t remaining(const Transfer* t) { return (t->token >> 16) & 0x7FFF; }

uint32_t control_token() { return control_seq; }

namespace {

// Masks the USB1 interrupt while a deferred request is ended from loop(). True when the request is
// still the current one and still open.
class Ep0Lock {
public:
    Ep0Lock() { NVIC_DISABLE_IRQ(IRQ_USB1); }
    ~Ep0Lock() { NVIC_ENABLE_IRQ(IRQ_USB1); }
    Ep0Lock(const Ep0Lock&) = delete;
    Ep0Lock& operator=(const Ep0Lock&) = delete;
};

bool take_deferred(uint32_t token)
{
    if (!control_deferred || token != control_seq) return false;
    control_deferred = false;
    return true;
}

}  // namespace

bool complete_in(uint32_t token, const void* data, uint16_t length)
{
    Ep0Lock lock;
    if (!take_deferred(token)) return false;
    const uint32_t n = clamp_length(length, deferred_setup.wLength);
    if (n) memcpy(ep0_buffer, data, n);
    ep0_transmit(ep0_buffer, n);
    return true;
}

bool complete_status(uint32_t token)
{
    Ep0Lock lock;
    if (!take_deferred(token)) return false;
    ep0_ack();
    return true;
}

bool stall_control(uint32_t token)
{
    Ep0Lock lock;
    if (!take_deferred(token)) return false;
    stall_ep0();
    log_event(EvStall, deferred_setup.bmRequestType, deferred_setup.bRequest,
              (static_cast<uint32_t>(deferred_setup.wValue) << 16) | deferred_setup.wIndex);
    return true;
}

__attribute__((weak)) void before_reset() {}

void reboot_to_bootloader()
{
    __disable_irq();
    before_reset();
    if (!(HW_OCOTP_CFG5 & 0x02)) {
        asm volatile("bkpt #251");  // the bootloader chip takes over (HalfKay)
    }
    SCB_AIRCR = 0x05FA0004;  // secure-mode parts: plain system reset
    for (;;) {}
}

void log_event(uint8_t kind, uint8_t a, uint16_t b, uint32_t c)
{
    const uint8_t head = event_head;
    const uint8_t next = static_cast<uint8_t>((head + 1) % (sizeof events / sizeof events[0]));
    if (next == event_tail) return;  // full: drop
    events[head] = Event{kind, a, b, c};
    event_head = next;
}

bool pop_event(Event& e)
{
    const uint8_t tail = event_tail;
    if (tail == event_head) return false;
    e = events[tail];
    event_tail = static_cast<uint8_t>((tail + 1) % (sizeof events / sizeof events[0]));
    return true;
}

}  // namespace usbdev
