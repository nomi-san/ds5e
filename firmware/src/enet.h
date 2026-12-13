// Ethernet on the Teensy 4.1: the i.MX RT1062's ENET MAC with the board's TI DP83825I PHY, in RMII
// mode, the MCU driving the 50 MHz reference clock. MIT License.
//
// Written from the i.MX RT1060 reference manual (ENET, IOMUXC and CCM chapters) and the DP83825I
// datasheet; pins and straps follow the Teensy 4.1 schematic. Everything is polled from loop(), MDIO
// included, so nothing waits on the PHY once it is up. Descriptors and buffers are ordinary globals in
// DTCM, which the ENET DMA reaches without cache maintenance.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace enet {

constexpr size_t kBufferSize = 1536;  // a whole frame per descriptor; MRBR wants a multiple of 64

struct Link {
    bool up = false;
    bool speed_100 = false;  // false: 10 Mbps
    bool full_duplex = false;
    bool crossover = false;  // MDI-X in use

    bool operator==(const Link& o) const
    {
        return up == o.up && speed_100 == o.speed_100 && full_duplex == o.full_duplex && crossover == o.crossover;
    }
    bool operator!=(const Link& o) const { return !(*this == o); }
};

struct Counters {
    // The MAC's statistics, accumulated once a second.
    uint32_t rx_ok = 0;
    uint32_t tx_ok = 0;
    uint32_t rx_crc = 0;        // frames with a bad CRC
    uint32_t rx_align = 0;      // frames that ended between bytes
    uint32_t rx_overflow = 0;   // frames lost to a full receive FIFO
    uint32_t rx_fragments = 0;  // short frames with a bad CRC
    uint32_t rx_jabbers = 0;    // overlong frames with a bad CRC
    // The PHY's, accumulated once a second.
    uint32_t phy_rx_errors = 0;       // RECR: invalid symbols while receiving
    uint32_t phy_false_carriers = 0;  // FCSCR: false carrier events
    // The driver's.
    uint32_t rx_dropped = 0;    // received descriptors with error bits
    uint32_t tx_errors = 0;     // sent descriptors the MAC returned with an error
    uint32_t link_changes = 0;
};

enum class State : uint8_t { Off, Starting, NoPhy, Running };

// Starts the clocks and the PHY's power-up, which poll() continues; mac: the address to receive on.
void begin(const uint8_t mac[6]);
void stop();  // the MAC and its DMA reset, the PHY held in reset and powered down

// From loop(): PHY bring-up, link polling, counters, and the MAC's (re)start. True when the link
// changed; link() tells how.
bool poll(uint32_t now_us);

State       state();
const Link& link();
uint16_t    phy_revision();  // the PHY's model and revision (PHYIDR2), 0 until it answered

// The next received frame without its FCS: its length, 0 when none. `frame` stays valid until
// release(), which hands the buffer back to the MAC.
size_t receive(const uint8_t*& frame);
void   release();

// A free transmit buffer of kBufferSize bytes, or nullptr; transmit() sends what was written there.
uint8_t* transmit_buffer();
void     transmit(size_t length);

Counters counters();

}  // namespace enet
