// A board in software: the board's session behind a UDP socket on this computer, with a pretend
// console that reads the input every 4 ms as a PS5 does. For tests, and for developing hosts
// without the hardware. MIT License.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

#include "ds5e/board_session.hpp"
#include "ds5e/net.hpp"
#include "ds5e/protocol.h"
#include "ds5e/types.hpp"

namespace ds5e {

class VirtualBoard {
public:
    struct Options {
        Endpoint      bind{kLoopback, 0};  // a real board listens on DS5E_DEFAULT_PORT
        BoardIdentity identity;
        uint8_t       key[DS5E_KEY_SIZE] = {};
        bool          development = false;  // tags ignored, zero tags sent (spec §10)
        bool          raise_timer_resolution = true;
        // On the board's thread, no lock held, at the console's read after a change (input or
        // input_state; the timestamp alone is not a change).
        std::function<void(const ds5e_state& input, uint8_t input_state)> on_input;
        // On the board's thread when a session opens (session_id != 0) or ends.
        std::function<void(uint32_t session_id, const Endpoint& host)> on_session;
    };

    struct Stats {
        uint64_t received = 0;  // datagrams
        uint64_t states = 0;    // of them STATE, accepted or not
        uint64_t sent = 0;
        uint64_t console_reads = 0;
    };

    explicit VirtualBoard(const Options& options);  // throws std::system_error
    ~VirtualBoard();
    VirtualBoard(const VirtualBoard&) = delete;
    VirtualBoard& operator=(const VirtualBoard&) = delete;

    Endpoint   local_endpoint() const;
    ds5e_state input() const;  // what the board presents now
    uint8_t    input_state() const;
    uint32_t   session_id() const;
    Stats      stats() const;

    // The console's side: what a game sends to the controller.
    void set_output_report(const uint8_t* report, size_t length);
    void set_haptics(uint8_t left, uint8_t right);
    // A power cycle: the session state starts over from a new seed, on the same socket.
    void reboot();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ds5e
