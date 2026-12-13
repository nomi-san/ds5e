// Ethernet on the Teensy 4.1. MIT License.
#include "enet.h"

#include <Arduino.h>
#include <string.h>

namespace enet {
namespace {

// --- Pins (Teensy 4.1 schematic) ------------------------------------------------------------------
// PHY power enable on GPIO_B0_15 and its active-low reset on GPIO_B0_14: GPIO2 pins, which
// Teensyduino routes to their fast twin, GPIO7. RMII data on GPIO_B1_04..09 and 11 (ALT3), the
// reference clock on GPIO_B1_10 (ALT6), MDC and MDIO on GPIO_B1_14 and 15 (ALT0).
constexpr uint32_t kPhyPower = 1u << 15;
constexpr uint32_t kPhyReset = 1u << 14;

constexpr uint32_t kPadGpio = IOMUXC_PAD_DSE(7);
constexpr uint32_t kPadStrapHigh = IOMUXC_PAD_PUS(3) | IOMUXC_PAD_PUE | IOMUXC_PAD_PKE | IOMUXC_PAD_DSE(7);  // 22 kΩ up
constexpr uint32_t kPadStrapLow = IOMUXC_PAD_PUS(0) | IOMUXC_PAD_PUE | IOMUXC_PAD_PKE | IOMUXC_PAD_DSE(7);  // 100 kΩ down
// MDIO is open drain with the strongest pull-up the pad has; the board has none of its own.
constexpr uint32_t kPadMdio =
    IOMUXC_PAD_PUS(3) | IOMUXC_PAD_PUE | IOMUXC_PAD_PKE | IOMUXC_PAD_ODE | IOMUXC_PAD_DSE(5) | IOMUXC_PAD_SRE;
constexpr uint32_t kPadRmii =
    IOMUXC_PAD_PUS(2) | IOMUXC_PAD_PUE | IOMUXC_PAD_PKE | IOMUXC_PAD_SPEED(3) | IOMUXC_PAD_DSE(5) | IOMUXC_PAD_SRE;
constexpr uint32_t kPadRefClock = IOMUXC_PAD_DSE(6) | IOMUXC_PAD_SRE;
constexpr uint32_t kMuxGpio = 5;
constexpr uint32_t kMuxRmii = 3;
constexpr uint32_t kMuxMdio = 0;
constexpr uint32_t kMuxRefClock = 6 | 0x10;  // ALT6 with SION: the MAC takes in the clock it drives out

// --- DP83825I registers (datasheet, register maps) ----------------------------------------------------
constexpr uint8_t  kBMSR = 0x01;
constexpr uint8_t  kPHYIDR1 = 0x02;
constexpr uint8_t  kPHYIDR2 = 0x03;
constexpr uint8_t  kPHYSTS = 0x10;
constexpr uint8_t  kFCSCR = 0x14;  // false carrier events, cleared when read
constexpr uint8_t  kRECR = 0x15;   // receive errors, cleared when read
constexpr uint8_t  kRCSR = 0x17;
constexpr uint8_t  kLEDCR = 0x18;
constexpr uint16_t kBmsrLink = 1u << 2;  // latches low: a drop since the last read reads as no link
constexpr uint16_t kPhysts10Mbps = 1u << 1;
constexpr uint16_t kPhystsFullDuplex = 1u << 2;
constexpr uint16_t kPhystsMdix = 1u << 14;
constexpr uint16_t kRcsr50MHz = 1u << 7;      // RMII slave: 50 MHz on XI
constexpr uint16_t kRcsrElasticity2 = 1u;     // receive elasticity buffer: 2-bit tolerance
constexpr uint16_t kLedcrBlink10Hz = 1u << 9;
constexpr uint16_t kLedcrLinkHigh = 1u << 7;  // the link LED is active high

// --- Buffer descriptors -------------------------------------------------------------------------------
// The enhanced layout (ECR EN1588), little-endian (ECR DBSWP).
struct Descriptor {
    volatile uint16_t length;
    volatile uint16_t flags;
    volatile uint32_t buffer;
    volatile uint16_t extend0;
    volatile uint16_t extend1;
    volatile uint16_t checksum;
    volatile uint8_t  protocol;
    volatile uint8_t  header_length;
    volatile uint16_t reserved0;
    volatile uint16_t extend2;
    volatile uint32_t timestamp;
    volatile uint16_t reserved1[4];
};
static_assert(sizeof(Descriptor) == 32, "enhanced ENET descriptors are 32 bytes");

constexpr uint16_t kRxEmpty = 0x8000;
constexpr uint16_t kWrap = 0x2000;
constexpr uint16_t kRxLast = 0x0800;
// Length violation, non-octet, CRC, FIFO overrun, truncated.
constexpr uint16_t kRxErrors = 0x0020 | 0x0010 | 0x0004 | 0x0002 | 0x0001;
constexpr uint16_t kTxReady = 0x8000;
constexpr uint16_t kTxLast = 0x0800;
constexpr uint16_t kTxCrc = 0x0400;    // the MAC appends the CRC
constexpr uint16_t kTxError = 0x8000;  // extend0

// Reserved ECR bits 30:28 are always written as ones.
constexpr uint32_t kEcr = 0x70000000u | ENET_ECR_DBSWP | ENET_ECR_EN1588;
constexpr uint32_t kMaxFrame = 1518;  // with the CRC, without a VLAN tag

constexpr size_t kRxCount = 8;
constexpr size_t kTxCount = 4;

alignas(64) Descriptor rx_ring[kRxCount];
alignas(64) Descriptor tx_ring[kTxCount];
alignas(64) uint8_t    rx_buffers[kRxCount][kBufferSize];
alignas(64) uint8_t    tx_buffers[kTxCount][kBufferSize];
size_t rx_next = 0;
size_t tx_next = 0;

// --- State --------------------------------------------------------------------------------------------
enum class Step : uint8_t { Off, PoweringUp, LeavingReset, Running, NoPhy };
enum class Mdio : uint8_t { Idle, Bmsr, Physts, Recr, Fcscr };

constexpr uint32_t kPowerUpUs = 50'000;   // power to the first MDIO access, with margin
constexpr uint32_t kResetPulseUs = 100;   // datasheet: 25 µs at least
constexpr uint32_t kResetToMdioUs = 2'000;
constexpr uint32_t kLinkPollUs = 100'000;
constexpr uint32_t kCounterPollUs = 1'000'000;

Step     step = Step::Off;
uint32_t step_at_us = 0;
Mdio     mdio = Mdio::Idle;
uint32_t next_link_poll_us = 0;
uint32_t next_counter_poll_us = 0;
uint8_t  own_mac[6];
Link     current;
Link     pending;
uint16_t phy_id2 = 0;
Counters counts;
uint16_t mib_last[7];

bool reached(uint32_t now_us, uint32_t deadline_us) { return static_cast<int32_t>(now_us - deadline_us) >= 0; }

void barrier() { __asm__ volatile("dsb" ::: "memory"); }

// --- MDIO (clause 22, PHY address 0 from the straps) -----------------------------------------------
void mdio_start(uint32_t op, uint8_t reg, uint16_t data = 0)
{
    ENET_EIR = ENET_EIR_MII;
    ENET_MMFR = ENET_MMFR_ST(1) | ENET_MMFR_OP(op) | ENET_MMFR_PA(0) | ENET_MMFR_RA(reg) | ENET_MMFR_TA(2) |
                ENET_MMFR_DATA(data);
}

bool mdio_done() { return (ENET_EIR & ENET_EIR_MII) != 0; }

uint16_t mdio_result()
{
    ENET_EIR = ENET_EIR_MII;
    return static_cast<uint16_t>(ENET_MMFR & 0xFFFF);
}

// Blocking, for the bring-up only: a frame is 64 MDC periods, about 26 µs.
bool mdio_wait()
{
    const uint32_t start = micros();
    while (!mdio_done()) {
        if (micros() - start > 1000) return false;
    }
    return true;
}

uint16_t mdio_read(uint8_t reg)
{
    mdio_start(2, reg);
    return mdio_wait() ? mdio_result() : 0xFFFF;
}

void mdio_write(uint8_t reg, uint16_t value)
{
    mdio_start(1, reg, value);
    if (mdio_wait()) ENET_EIR = ENET_EIR_MII;
}

// --- Bring-up -----------------------------------------------------------------------------------------
void start_clocks()
{
    CCM_CCGR1 |= CCM_CCGR1_ENET(CCM_CCGR_ON);
    // PLL6, the ENET PLL, at 50 MHz for the RMII reference clock.
    CCM_ANALOG_PLL_ENET_SET = CCM_ANALOG_PLL_ENET_BYPASS;
    CCM_ANALOG_PLL_ENET_CLR = CCM_ANALOG_PLL_ENET_BYPASS_CLK_SRC(3) | CCM_ANALOG_PLL_ENET_ENET2_DIV_SELECT(3) |
                              CCM_ANALOG_PLL_ENET_DIV_SELECT(3);
    CCM_ANALOG_PLL_ENET_SET =
        CCM_ANALOG_PLL_ENET_ENET_25M_REF_EN | CCM_ANALOG_PLL_ENET_ENABLE | CCM_ANALOG_PLL_ENET_DIV_SELECT(1);
    CCM_ANALOG_PLL_ENET_CLR = CCM_ANALOG_PLL_ENET_POWERDOWN;
    const uint32_t start = micros();
    while (!(CCM_ANALOG_PLL_ENET & CCM_ANALOG_PLL_ENET_LOCK) && micros() - start < 10'000) {
    }
    CCM_ANALOG_PLL_ENET_CLR = CCM_ANALOG_PLL_ENET_BYPASS;
    // ENET1's reference clock comes from the PLL and goes out on its pad.
    IOMUXC_GPR_GPR1 = (IOMUXC_GPR_GPR1 & ~IOMUXC_GPR_GPR1_ENET1_CLK_SEL) | IOMUXC_GPR_GPR1_ENET_IPG_CLK_S_EN |
                      IOMUXC_GPR_GPR1_ENET1_TX_CLK_DIR;
    // MDC at 2.5 MHz at most (clause 22): bus clock / ((MII_SPEED + 1) * 2). MDIO held 2 bus clocks
    // after MDC rises, over the 10 ns the clause asks for.
    const uint32_t divider = (F_BUS_ACTUAL + 4'999'999) / 5'000'000;
    ENET_MSCR = ENET_MSCR_MII_SPEED(divider - 1) | ENET_MSCR_HOLDTIME(1);
}

// What the PHY needs before it powers up: its straps (latched when it leaves reset), its power and
// reset lines, MDIO, and the reference clock running on XI.
void phy_pins()
{
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_04 = kPadStrapLow;   // RXD0: PHY address bit 0 = 0
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_06 = kPadStrapLow;   // CRS_DV: PHY address bit 1 = 0
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_05 = kPadStrapHigh;  // RXD1: RMII slave (50 MHz clock in)
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_11 = kPadStrapLow;   // RX_ER: auto-MDIX on

    IOMUXC_SW_PAD_CTL_PAD_GPIO_B0_15 = kPadGpio;
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B0_14 = kPadGpio;
    IOMUXC_SW_MUX_CTL_PAD_GPIO_B0_15 = kMuxGpio;
    IOMUXC_SW_MUX_CTL_PAD_GPIO_B0_14 = kMuxGpio;
    GPIO7_GDIR |= kPhyPower | kPhyReset;
    GPIO7_DR_CLEAR = kPhyPower;
    GPIO7_DR_SET = kPhyReset;  // not in reset yet: the pulse comes after power-up

    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_15 = kPadMdio;
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_14 = kPadRmii;
    IOMUXC_SW_MUX_CTL_PAD_GPIO_B1_15 = kMuxMdio;
    IOMUXC_SW_MUX_CTL_PAD_GPIO_B1_14 = kMuxMdio;
    IOMUXC_ENET_MDIO_SELECT_INPUT = 2;  // MDIO in from GPIO_B1_15

    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_10 = kPadRefClock;
    IOMUXC_SW_MUX_CTL_PAD_GPIO_B1_10 = kMuxRefClock;
}

// The RMII data pins, once the PHY has latched its straps.
void rmii_pins()
{
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_04 = kPadRmii;  // RXD0
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_05 = kPadRmii;  // RXD1
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_06 = kPadRmii;  // CRS_DV
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_11 = kPadRmii;  // RX_ER
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_07 = kPadRmii;  // TXD0
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_08 = kPadRmii;  // TXD1
    IOMUXC_SW_PAD_CTL_PAD_GPIO_B1_09 = kPadRmii;  // TX_EN
    IOMUXC_SW_MUX_CTL_PAD_GPIO_B1_04 = kMuxRmii;
    IOMUXC_SW_MUX_CTL_PAD_GPIO_B1_05 = kMuxRmii;
    IOMUXC_SW_MUX_CTL_PAD_GPIO_B1_06 = kMuxRmii;
    IOMUXC_SW_MUX_CTL_PAD_GPIO_B1_11 = kMuxRmii;
    IOMUXC_SW_MUX_CTL_PAD_GPIO_B1_07 = kMuxRmii;
    IOMUXC_SW_MUX_CTL_PAD_GPIO_B1_08 = kMuxRmii;
    IOMUXC_SW_MUX_CTL_PAD_GPIO_B1_09 = kMuxRmii;
    IOMUXC_ENET_IPG_CLK_RMII_SELECT_INPUT = 1;  // GPIO_B1_10
    IOMUXC_ENET0_RXDATA_SELECT_INPUT = 1;       // GPIO_B1_04
    IOMUXC_ENET1_RXDATA_SELECT_INPUT = 1;       // GPIO_B1_05
    IOMUXC_ENET_RXEN_SELECT_INPUT = 1;          // GPIO_B1_06
    IOMUXC_ENET_RXERR_SELECT_INPUT = 1;         // GPIO_B1_11
}

// --- Counters -----------------------------------------------------------------------------------------
volatile uint32_t* const kMib[7] = {&ENET_IEEE_R_FRAME_OK, &ENET_IEEE_T_FRAME_OK, &ENET_IEEE_R_CRC,
                                    &ENET_IEEE_R_ALIGN,    &ENET_IEEE_R_MACERR,   &ENET_RMON_R_FRAG,
                                    &ENET_RMON_R_JAB};

// The frame counters are 16 bits wide: add what each moved since the last look.
void update_mib()
{
    uint32_t* const sums[7] = {&counts.rx_ok,    &counts.tx_ok,       &counts.rx_crc,    &counts.rx_align,
                               &counts.rx_overflow, &counts.rx_fragments, &counts.rx_jabbers};
    for (size_t i = 0; i < 7; ++i) {
        const uint16_t now = static_cast<uint16_t>(*kMib[i]);
        *sums[i] += static_cast<uint16_t>(now - mib_last[i]);
        mib_last[i] = now;
    }
}

// A MAC restart may reset the counters (seen 2026-12-10: a link flap turned 4 sent frames into 65538):
// count up to the restart, then start again from whatever they read after it.
void rebase_mib()
{
    for (size_t i = 0; i < 7; ++i) mib_last[i] = static_cast<uint16_t>(*kMib[i]);
}

// --- MAC ----------------------------------------------------------------------------------------------
// Stopping the MAC (ETHEREN off) also resets its descriptor pointers to the start of the rings.
void mac_stop()
{
    update_mib();
    ENET_ECR = kEcr;
    rebase_mib();
}

void mac_start(const Link& l)
{
    mac_stop();
    for (size_t i = 0; i < kRxCount; ++i) {
        Descriptor& d = rx_ring[i];
        d.length = 0;
        d.buffer = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rx_buffers[i]));
        d.extend0 = 0;
        d.extend1 = 0;  // no interrupt: loop() polls
        d.flags = static_cast<uint16_t>(kRxEmpty | (i == kRxCount - 1 ? kWrap : 0));
    }
    for (size_t i = 0; i < kTxCount; ++i) {
        Descriptor& d = tx_ring[i];
        d.length = 0;
        d.buffer = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(tx_buffers[i]));
        d.extend0 = 0;
        d.extend1 = 0;
        d.flags = static_cast<uint16_t>(i == kTxCount - 1 ? kWrap : 0);
    }
    rx_next = tx_next = 0;

    ENET_EIMR = 0;
    ENET_EIR = 0xFFFFFFFFu;
    // RMII, no CRC in the buffers, MAC control frames (pause) dropped, broadcasts accepted.
    ENET_RCR = ENET_RCR_MAX_FL(kMaxFrame) | ENET_RCR_CFEN | ENET_RCR_CRCFWD | ENET_RCR_RMII_MODE |
               ENET_RCR_MII_MODE | (l.speed_100 ? 0 : ENET_RCR_RMII_10T) | (l.full_duplex ? 0 : ENET_RCR_DRT);
    ENET_TCR = l.full_duplex ? ENET_TCR_FDEN : 0;
    ENET_RACC = ENET_RACC_LINEDIS;  // the MAC discards frames with errors (and counts them)
    ENET_TACC = 0;                   // the stack writes every checksum itself
    ENET_TFWR = ENET_TFWR_STRFWD;    // send once the whole frame is in the FIFO: no underruns
    ENET_RSFL = 0;
    ENET_PALR = static_cast<uint32_t>(own_mac[0]) << 24 | static_cast<uint32_t>(own_mac[1]) << 16 |
                static_cast<uint32_t>(own_mac[2]) << 8 | own_mac[3];
    ENET_PAUR = static_cast<uint32_t>(own_mac[4]) << 24 | static_cast<uint32_t>(own_mac[5]) << 16;
    ENET_IAUR = 0;
    ENET_IALR = 0;
    ENET_GAUR = 0;
    ENET_GALR = 0;
    ENET_RDSR = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rx_ring));
    ENET_TDSR = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(tx_ring));
    ENET_MRBR = kBufferSize;
    barrier();
    ENET_ECR = kEcr | ENET_ECR_ETHEREN;
    rebase_mib();
    ENET_RDAR = ENET_RDAR_RDAR;
}

// --- MDIO polling while running ---------------------------------------------------------------------------
bool apply(const Link& l)
{
    if (l == current) return false;
    if (l.up) {
        mac_start(l);
    } else {
        mac_stop();
    }
    current = l;
    ++counts.link_changes;
    return true;
}

bool poll_phy(uint32_t now_us)
{
    switch (mdio) {
    case Mdio::Idle:
        if (reached(now_us, next_link_poll_us)) {
            mdio_start(2, kBMSR);
            mdio = Mdio::Bmsr;
        } else if (reached(now_us, next_counter_poll_us)) {
            update_mib();
            mdio_start(2, kRECR);
            mdio = Mdio::Recr;
        }
        return false;
    case Mdio::Bmsr: {
        if (!mdio_done()) return false;
        const bool up = (mdio_result() & kBmsrLink) != 0;
        if (up) {
            mdio_start(2, kPHYSTS);
            mdio = Mdio::Physts;
            return false;
        }
        mdio = Mdio::Idle;
        next_link_poll_us = now_us + kLinkPollUs;
        return apply(Link());
    }
    case Mdio::Physts: {
        if (!mdio_done()) return false;
        const uint16_t s = mdio_result();
        mdio = Mdio::Idle;
        next_link_poll_us = now_us + kLinkPollUs;
        Link l;
        l.up = true;
        l.speed_100 = (s & kPhysts10Mbps) == 0;
        l.full_duplex = (s & kPhystsFullDuplex) != 0;
        l.crossover = (s & kPhystsMdix) != 0;
        return apply(l);
    }
    case Mdio::Recr:
        if (!mdio_done()) return false;
        counts.phy_rx_errors += mdio_result();
        mdio_start(2, kFCSCR);
        mdio = Mdio::Fcscr;
        return false;
    case Mdio::Fcscr:
        if (!mdio_done()) return false;
        counts.phy_false_carriers += mdio_result();
        mdio = Mdio::Idle;
        next_counter_poll_us = now_us + kCounterPollUs;
        return false;
    }
    return false;
}

}  // namespace

void stop()
{
    if (step == Step::Off) return;  // never clocked: its registers must not be touched
    ENET_EIMR = 0;
    ENET_ECR = ENET_ECR_RESET;
    GPIO7_DR_CLEAR = kPhyReset | kPhyPower;
    step = Step::Off;
}

void begin(const uint8_t mac[6])
{
    memcpy(own_mac, mac, sizeof own_mac);
    start_clocks();
    ENET_MIBC = 0;  // statistics on
    rebase_mib();
    phy_pins();
    GPIO7_DR_SET = kPhyPower;
    step = Step::PoweringUp;
    step_at_us = micros() + kPowerUpUs;
}

bool poll(uint32_t now_us)
{
    switch (step) {
    case Step::Off:
    case Step::NoPhy:
        return false;
    case Step::PoweringUp:
        if (!reached(now_us, step_at_us)) return false;
        GPIO7_DR_CLEAR = kPhyReset;
        delayMicroseconds(kResetPulseUs);
        GPIO7_DR_SET = kPhyReset;
        step = Step::LeavingReset;
        step_at_us = micros() + kResetToMdioUs;
        return false;
    case Step::LeavingReset: {
        if (!reached(now_us, step_at_us)) return false;
        // A DP83825I answers with its OUI in PHYIDR1 and model 0x14 in PHYIDR2.
        const uint16_t id1 = mdio_read(kPHYIDR1);
        const uint16_t id2 = mdio_read(kPHYIDR2);
        if (id1 != 0x2000 || (id2 & 0xFFF0) != 0xA140) {
            GPIO7_DR_CLEAR = kPhyPower;
            step = Step::NoPhy;
            return false;
        }
        phy_id2 = id2;
        mdio_write(kLEDCR, kLedcrBlink10Hz | kLedcrLinkHigh);
        mdio_write(kRCSR, kRcsr50MHz | kRcsrElasticity2);  // the strap may be too weak to rely on
        rmii_pins();
        step = Step::Running;
        next_link_poll_us = now_us;
        next_counter_poll_us = now_us + kCounterPollUs;
        return false;
    }
    case Step::Running:
        return poll_phy(now_us);
    }
    return false;
}

State state()
{
    switch (step) {
    case Step::Off: return State::Off;
    case Step::NoPhy: return State::NoPhy;
    case Step::Running: return State::Running;
    default: return State::Starting;
    }
}

const Link& link() { return current; }

uint16_t phy_revision() { return phy_id2; }

size_t receive(const uint8_t*& frame)
{
    if (step != Step::Running || !current.up) return 0;
    for (;;) {
        Descriptor& d = rx_ring[rx_next];
        const uint16_t flags = d.flags;
        if (flags & kRxEmpty) return 0;
        barrier();  // the descriptor before the buffer it describes
        const size_t length = d.length;
        if ((flags & kRxLast) && !(flags & kRxErrors) && length <= kBufferSize) {
            frame = rx_buffers[rx_next];
            return length;
        }
        ++counts.rx_dropped;
        release();
    }
}

void release()
{
    Descriptor& d = rx_ring[rx_next];
    barrier();  // done with the buffer before the MAC may fill it again
    d.flags = static_cast<uint16_t>((d.flags & kWrap) | kRxEmpty);
    rx_next = (rx_next + 1) % kRxCount;
    ENET_RDAR = ENET_RDAR_RDAR;
}

uint8_t* transmit_buffer()
{
    if (step != Step::Running || !current.up) return nullptr;
    Descriptor& d = tx_ring[tx_next];
    if (d.flags & kTxReady) return nullptr;  // every descriptor still busy
    if (d.extend0 & kTxError) {
        ++counts.tx_errors;
        d.extend0 = 0;
    }
    return tx_buffers[tx_next];
}

void transmit(size_t length)
{
    Descriptor& d = tx_ring[tx_next];
    d.length = static_cast<uint16_t>(length);
    d.extend1 = 0;
    barrier();  // the frame before the ready bit
    d.flags = static_cast<uint16_t>((d.flags & kWrap) | kTxReady | kTxLast | kTxCrc);
    barrier();
    ENET_TDAR = ENET_TDAR_TDAR;
    tx_next = (tx_next + 1) % kTxCount;
}

Counters counters() { return counts; }

}  // namespace enet
