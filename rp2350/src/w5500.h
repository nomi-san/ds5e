// W5500 Ethernet driver in Socket 0 MACRAW mode over SPI0. MIT License.
//
// Presents the same frame-level interface as the Teensy ENET driver so firmware/lib/net
// runs unchanged. Socket 0 owns the entire 16 KB RX and 16 KB TX hardware buffers; the W5500
// checks and strips the 4-byte FCS in hardware and filters frames by MAC (broadcast allowed,
// IPv4/IPv6 multicast blocked).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace w5500 {

constexpr size_t kBufferSize = 1536;

struct Link {
    bool up = false;
    bool speed_100 = false;
    bool full_duplex = false;

    bool operator==(const Link& o) const
    {
        return up == o.up && speed_100 == o.speed_100 && full_duplex == o.full_duplex;
    }
    bool operator!=(const Link& o) const { return !(*this == o); }
};

struct Counters {
    uint32_t rx_ok = 0;
    uint32_t tx_ok = 0;
    uint32_t rx_dropped = 0;
    uint32_t tx_dropped = 0;
    uint32_t link_changes = 0;
};

enum class State : uint8_t { Off, NoChip, Running };

void begin(const uint8_t mac[6]);
void stop();

// Polls PHY link state (every 20 ms). Returns true when link() changed.
bool poll(uint32_t now_us);

State       state();
const Link& link();
uint8_t     chip_version();  // 0x04 when W5500 answered, 0 otherwise

// Returns the next received Ethernet II frame (without FCS), or 0 when none.
// Pointer stays valid until release().
size_t receive(const uint8_t*& frame);
void   release();

// Returns a buffer of kBufferSize bytes when Socket 0 TX FIFO has room, or nullptr.
uint8_t* transmit_buffer();
void     transmit(size_t length);

Counters counters();

}  // namespace w5500
