// The host side over UDP: one socket, the sessions of any number of boards, and an I/O thread.
// MIT License.
//
// set_state() sends on the caller's thread, so a change reaches the wire without a thread hop.
// The I/O thread receives, runs the sessions' timers (heartbeat, handshake retries, link timeout)
// and calls Options::on_event. Every call is thread-safe.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "ds5e/host_session.hpp"
#include "ds5e/net.hpp"
#include "ds5e/protocol.h"
#include "ds5e/types.hpp"

namespace ds5e {

class Host {
public:
    using BoardId = uint32_t;

    struct Event {
        BoardId            board = 0;
        HostSession::Event event;  // event.at_us on session_clock(monotonic_us())
    };

    struct Options {
        Endpoint bind{kAnyAddress, 0};       // port 0: the system's pick (no firewall prompt on Windows)
        bool     raise_timer_resolution = true;  // Windows: see TimerResolution
        // Called on the I/O thread with no lock held: it may call back into the Host. Keep it short.
        std::function<void(const Event&)> on_event;
    };

    struct BoardConfig {
        Endpoint             address;         // the board's IPv4 address and port
        uint8_t              key[DS5E_KEY_SIZE] = {};
        bool                 development = false;  // no key, zero tags (spec §10); a development board only
        HostSession::Options session;         // subscriptions and failsafe
    };

    struct Stats {
        uint64_t sent = 0;
        uint64_t send_failed = 0;
        uint64_t received = 0;
        uint64_t unknown_source = 0;  // datagrams from no board of ours
        // The I/O thread's passes, by what began them. A loop that waits has about one pass a
        // deadline or datagram; one that polls would have an order of magnitude more.
        uint64_t passes_deadline = 0;
        uint64_t passes_datagram = 0;
        uint64_t passes_wake = 0;
    };

    Host();                                 // default Options; throws std::system_error
    explicit Host(const Options& options);  // throws std::system_error
    ~Host();                                // closes every live session
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    BoardId add_board(const BoardConfig& config);  // the handshake starts at once
    bool    remove_board(BoardId board);           // sends CLOSE when live
    // Sends at once when the controller state changed; the I/O thread repeats it as the heartbeat.
    bool set_state(BoardId board, const ds5e_state& state);

    HostSession::Link link(BoardId board) const;  // Idle for an unknown board
    Endpoint          local_endpoint() const;
    Stats             stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ds5e
