// Finding boards (spec §9), sans-IO like the sessions. MIT License.
//
// HELLO goes to a broadcast address, or to one board's own address, a few times over (UDP loses
// datagrams), and every CHALLENGE that comes back names a board. The board's nonce in it is not
// used: a session starts with its own HELLO.
#pragma once

#include <cstddef>
#include <cstdint>

#include "ds5e/protocol.h"
#include "ds5e/types.hpp"

namespace ds5e {

class Discovery {
public:
    static constexpr uint32_t kHellos = 3;
    static constexpr uint32_t kHelloSpacingMs = 100;
    static constexpr size_t   kMaxFound = 64;

    struct Found {
        Endpoint       from;
        ds5e_challenge challenge{};
        uint32_t       at_us = 0;
    };

    void start(const Endpoint& target, uint32_t now_us);  // the first HELLO goes at once
    void handle_datagram(const Endpoint& from, const uint8_t* data, size_t length, uint32_t now_us);
    void handle_timeout(uint32_t now_us);

    bool   poll_transmit(Transmit& out);
    bool   poll_found(Found& out);  // each board once (by board_id and address), first answer first
    bool   poll_timeout(uint32_t& deadline_us) const;  // false once every HELLO went out
    size_t found_count() const { return found_count_; }
    uint32_t ignored() const { return ignored_; }  // datagrams that were not a CHALLENGE

private:
    void send_hello(uint32_t now_us);

    Endpoint target_;
    uint32_t hellos_sent_ = kHellos;  // nothing to send until start()
    uint32_t next_hello_us_ = 0;

    Ring<Transmit, 2> tx_;
    Found    found_[kMaxFound];
    size_t   found_count_ = 0;
    size_t   reported_ = 0;
    uint32_t ignored_ = 0;
};

}  // namespace ds5e
