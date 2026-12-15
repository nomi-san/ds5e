// W5500 Ethernet driver in Socket 0 MACRAW mode over SPI0. MIT License.
#include "w5500.h"

#include <string.h>

#include "board_pins.h"
#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "pico/time.h"

namespace w5500 {
namespace {

// Control byte block select bits (BSB[4:0]).
constexpr uint8_t kBsbCommon = 0x00;
constexpr uint8_t kBsbSock0Reg = 0x01;
constexpr uint8_t kBsbSock0Tx = 0x02;
constexpr uint8_t kBsbSock0Rx = 0x03;

// Common registers.
constexpr uint16_t kRegMr = 0x0000;
constexpr uint16_t kRegShar = 0x0009;
constexpr uint16_t kRegPhycfgr = 0x002E;
constexpr uint16_t kRegVersionr = 0x0039;

// Socket registers.
constexpr uint16_t kSnMr = 0x0000;
constexpr uint16_t kSnCr = 0x0001;
constexpr uint16_t kSnIr = 0x0002;
constexpr uint16_t kSnSr = 0x0003;
constexpr uint16_t kSnRxbufSize = 0x001E;
constexpr uint16_t kSnTxbufSize = 0x001F;
constexpr uint16_t kSnTxFsr = 0x0020;
constexpr uint16_t kSnTxWr = 0x0024;
constexpr uint16_t kSnRxRsr = 0x0026;
constexpr uint16_t kSnRxRd = 0x0028;

// Socket 0 MACRAW mode: MFEN (bit 7) | MMB (bit 5) | MIP6B (bit 4) | MACRAW (0x04).
// Allows our MAC + broadcast (for ARP and discovery), drops random unicast & multicast in silicon.
constexpr uint8_t kS0MrMacraw = 0xB4;
constexpr uint8_t kSnCrOpen = 0x01;
constexpr uint8_t kSnCrClose = 0x10;
constexpr uint8_t kSnCrSend = 0x20;
constexpr uint8_t kSnCrRecv = 0x40;
constexpr uint8_t kSnSrMacraw = 0x42;

constexpr uint32_t kLinkPollIntervalUs = 20'000;

State    driver_state = State::Off;
Link     cur_link = {};
Counters stats = {};
uint8_t  detected_version = 0;
uint32_t last_link_poll_us = 0;

uint8_t rx_frame[kBufferSize];
uint8_t tx_frame[kBufferSize];
bool    rx_held = false;

inline void cs_low()
{
    gpio_put(pins::kW5500CsPin, 0);
}

inline void cs_high()
{
    gpio_put(pins::kW5500CsPin, 1);
}

void spi_read(uint16_t addr, uint8_t bsb, uint8_t* dst, size_t len)
{
    const uint8_t hdr[3] = {
        static_cast<uint8_t>(addr >> 8),
        static_cast<uint8_t>(addr & 0xFFu),
        static_cast<uint8_t>(bsb << 3),
    };
    cs_low();
    spi_write_blocking(pins::kW5500Spi, hdr, sizeof(hdr));
    spi_read_blocking(pins::kW5500Spi, 0x00, dst, len);
    cs_high();
}

void spi_write(uint16_t addr, uint8_t bsb, const uint8_t* src, size_t len)
{
    const uint8_t hdr[3] = {
        static_cast<uint8_t>(addr >> 8),
        static_cast<uint8_t>(addr & 0xFFu),
        static_cast<uint8_t>((bsb << 3) | 0x04u),
    };
    cs_low();
    spi_write_blocking(pins::kW5500Spi, hdr, sizeof(hdr));
    spi_write_blocking(pins::kW5500Spi, src, len);
    cs_high();
}

uint8_t read8(uint16_t addr, uint8_t bsb)
{
    uint8_t v = 0;
    spi_read(addr, bsb, &v, 1);
    return v;
}

void write8(uint16_t addr, uint8_t bsb, uint8_t v)
{
    spi_write(addr, bsb, &v, 1);
}

uint16_t read16(uint16_t addr, uint8_t bsb)
{
    uint8_t b[2] = {};
    spi_read(addr, bsb, b, 2);
    return static_cast<uint16_t>((static_cast<uint16_t>(b[0]) << 8) | b[1]);
}

void write16(uint16_t addr, uint8_t bsb, uint16_t v)
{
    const uint8_t b[2] = {static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v & 0xFFu)};
    spi_write(addr, bsb, b, 2);
}

// Asynchronous 16-bit W5500 counters (RX_RSR, TX_FSR) must be read until two reads agree.
uint16_t read16_stable(uint16_t addr, uint8_t bsb)
{
    uint16_t a = read16(addr, bsb);
    for (int i = 0; i < 4; ++i) {
        const uint16_t b = read16(addr, bsb);
        if (a == b) return a;
        a = b;
    }
    return a;
}

void exec_s0_cmd(uint8_t cmd)
{
    write8(kSnCr, kBsbSock0Reg, cmd);
    for (int i = 0; i < 10000; ++i) {
        if (read8(kSnCr, kBsbSock0Reg) == 0) return;
    }
}

Link read_phy_link()
{
    const uint8_t phy = read8(kRegPhycfgr, kBsbCommon);
    Link          l = {};
    l.up = (phy & 0x01u) != 0;
    l.speed_100 = (phy & 0x02u) != 0;
    l.full_duplex = (phy & 0x04u) != 0;
    return l;
}

}  // namespace

void begin(const uint8_t mac[6])
{
    driver_state = State::Off;
    cur_link = {};
    stats = {};
    detected_version = 0;
    rx_held = false;

    spi_init(pins::kW5500Spi, pins::kW5500SpiBaud);
    spi_set_format(pins::kW5500Spi, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(pins::kW5500MisoPin, GPIO_FUNC_SPI);
    gpio_set_function(pins::kW5500SckPin, GPIO_FUNC_SPI);
    gpio_set_function(pins::kW5500MosiPin, GPIO_FUNC_SPI);

    gpio_init(pins::kW5500CsPin);
    gpio_set_dir(pins::kW5500CsPin, GPIO_OUT);
    cs_high();

    gpio_init(pins::kW5500IntPin);
    gpio_set_dir(pins::kW5500IntPin, GPIO_IN);
    gpio_pull_up(pins::kW5500IntPin);

    gpio_init(pins::kW5500RstPin);
    gpio_set_dir(pins::kW5500RstPin, GPIO_OUT);
    gpio_put(pins::kW5500RstPin, 0);
    sleep_ms(5);
    gpio_put(pins::kW5500RstPin, 1);

    // Wait up to 200 ms for the W5500 PLL and SPI interface to come up.
    for (int i = 0; i < 40; ++i) {
        sleep_ms(5);
        detected_version = read8(kRegVersionr, kBsbCommon);
        if (detected_version == 0x04u) break;
    }
    if (detected_version != 0x04u) {
        driver_state = State::NoChip;
        return;
    }

    // Software reset registers cleanly.
    write8(kRegMr, kBsbCommon, 0x80u);
    for (int i = 0; i < 100; ++i) {
        if ((read8(kRegMr, kBsbCommon) & 0x80u) == 0) break;
        sleep_ms(1);
    }

    // Program our MAC address (used by MFEN hardware filter in MACRAW mode).
    spi_write(kRegShar, kBsbCommon, mac, 6);

    // Give Socket 0 the full 16 KB RX and 16 KB TX buffers; zero out Sockets 1..7.
    write8(kSnRxbufSize, kBsbSock0Reg, 16);
    write8(kSnTxbufSize, kBsbSock0Reg, 16);
    for (uint8_t s = 1; s < 8; ++s) {
        const uint8_t bsb = static_cast<uint8_t>(s * 4 + 1);
        write8(kSnRxbufSize, bsb, 0);
        write8(kSnTxbufSize, bsb, 0);
    }

    // Open Socket 0 in MACRAW mode.
    write8(kSnMr, kBsbSock0Reg, kS0MrMacraw);
    exec_s0_cmd(kSnCrOpen);
    if (read8(kSnSr, kBsbSock0Reg) != kSnSrMacraw) {
        driver_state = State::NoChip;
        return;
    }
    write8(kSnIr, kBsbSock0Reg, 0xFFu);

    driver_state = State::Running;
    last_link_poll_us = time_us_32();
    cur_link = read_phy_link();
}

void stop()
{
    if (driver_state == State::Running) {
        exec_s0_cmd(kSnCrClose);
    }
    gpio_put(pins::kW5500RstPin, 0);
    driver_state = State::Off;
    cur_link = {};
}

bool poll(uint32_t now_us)
{
    if (driver_state != State::Running) return false;
    if (static_cast<uint32_t>(now_us - last_link_poll_us) < kLinkPollIntervalUs) return false;
    last_link_poll_us = now_us;

    const Link l = read_phy_link();
    const bool changed = (l.up != cur_link.up) || (l.up && l != cur_link);
    cur_link = l;
    if (changed) {
        ++stats.link_changes;
        return true;
    }
    return false;
}

State state()
{
    return driver_state;
}

const Link& link()
{
    return cur_link;
}

uint8_t chip_version()
{
    return detected_version;
}

size_t receive(const uint8_t*& frame)
{
    frame = nullptr;
    if (driver_state != State::Running || rx_held) return 0;

    const uint16_t rsr = read16_stable(kSnRxRsr, kBsbSock0Reg);
    if (rsr < 2u) return 0;

    const uint16_t rd = read16(kSnRxRd, kBsbSock0Reg);
    uint8_t        len_hdr[2] = {};
    spi_read(rd, kBsbSock0Rx, len_hdr, 2);
    const uint16_t total_len = static_cast<uint16_t>((static_cast<uint16_t>(len_hdr[0]) << 8) | len_hdr[1]);

    // Sanity check: total_len includes the 2-byte header itself.
    if (total_len < 2u || total_len > rsr) {
        // Desynchronized FIFO: drop all queued bytes and recover cleanly.
        write16(kSnRxRd, kBsbSock0Reg, static_cast<uint16_t>(rd + rsr));
        exec_s0_cmd(kSnCrRecv);
        ++stats.rx_dropped;
        return 0;
    }

    const size_t frame_len = static_cast<size_t>(total_len - 2u);
    if (frame_len == 0 || frame_len > kBufferSize) {
        write16(kSnRxRd, kBsbSock0Reg, static_cast<uint16_t>(rd + total_len));
        exec_s0_cmd(kSnCrRecv);
        ++stats.rx_dropped;
        return 0;
    }

    spi_read(static_cast<uint16_t>(rd + 2u), kBsbSock0Rx, rx_frame, frame_len);
    write16(kSnRxRd, kBsbSock0Reg, static_cast<uint16_t>(rd + total_len));
    exec_s0_cmd(kSnCrRecv);

    ++stats.rx_ok;
    rx_held = true;
    frame = rx_frame;
    return frame_len;
}

void release()
{
    rx_held = false;
}

uint8_t* transmit_buffer()
{
    if (driver_state != State::Running || !cur_link.up) return nullptr;
    const uint16_t fsr = read16_stable(kSnTxFsr, kBsbSock0Reg);
    if (fsr < kBufferSize) {
        ++stats.tx_dropped;
        return nullptr;
    }
    return tx_frame;
}

void transmit(size_t length)
{
    if (driver_state != State::Running || length == 0 || length > kBufferSize) return;
    const uint16_t wr = read16(kSnTxWr, kBsbSock0Reg);
    spi_write(wr, kBsbSock0Tx, tx_frame, length);
    write16(kSnTxWr, kBsbSock0Reg, static_cast<uint16_t>(wr + length));
    exec_s0_cmd(kSnCrSend);
    ++stats.tx_ok;
}

Counters counters()
{
    return stats;
}

}  // namespace w5500
