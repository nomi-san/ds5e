// Host side of the ds5e session protocol (spec §6–§9). MIT License.
//
// Sans-IO, like BoardSession: the SDK owns the socket, the clock and the entropy, hands datagrams and
// the time in, sends what poll_transmit() returns, drains poll_event(), and calls handle_timeout()
// once poll_timeout() is reached.
#pragma once

#include <cstddef>
#include <cstdint>

#include "ds5e/nonce.hpp"
#include "ds5e/protocol.h"
#include "ds5e/types.hpp"
#include "ds5e/wire.hpp"

namespace ds5e {

class HostSession {
public:
    static constexpr size_t kTransmitQueue = 4;
    static constexpr size_t kEventQueue = 16;

    enum class Link : uint8_t {
        Idle,         // not started, or stopped
        Handshaking,  // HELLO/OPEN in flight
        Live,         // session open, STATUS arriving
        Unreachable,  // the handshake failed 5 times; still retrying every second
    };

    struct Options {
        uint32_t subscribe = DS5E_SUB_STATUS | DS5E_SUB_FEEDBACK_REPORT | DS5E_SUB_FEEDBACK_HAPTICS;
        uint16_t failsafe_ms = 0;            // 0: the board's default
        bool     allow_development = false;  // talk to development-mode boards (spec §10)
    };

    struct Event {
        enum class Kind : uint8_t { Link, Status, Feedback };
        Kind          kind = Kind::Link;
        uint32_t      at_us = 0;          // time of the input that produced the event
        Link          link = Link::Idle;  // Kind::Link: the new link state
        ds5e_status   status{};           // Kind::Status
        ds5e_feedback feedback{};         // Kind::Feedback
    };

    // seed: fresh entropy for every HostSession (see NonceSource). Starts in development mode.
    HostSession(const Endpoint& board, const Options& options, const uint8_t seed[NonceSource::kSeedSize]);

    void set_key(const uint8_t key[DS5E_KEY_SIZE]);  // call before start()
    void set_development_mode();                      // needs Options::allow_development

    // ---- Inputs. Every call carries the current time.
    void start(uint32_t now_us);  // (re)runs the handshake
    void stop(uint32_t now_us);   // sends CLOSE when live
    // Sends at once when the controller state changed; handle_timeout() repeats it as the heartbeat.
    void set_state(const ds5e_state& state, uint32_t now_us);
    void handle_datagram(const Endpoint& from, const uint8_t* data, size_t length, uint32_t now_us);
    void handle_timeout(uint32_t now_us);

    // ---- Outputs
    bool poll_transmit(Transmit& out);
    bool poll_event(Event& out);
    bool poll_timeout(uint32_t& deadline_us) const;  // false: idle

    Link                  link() const { return link_; }
    uint32_t              session_id() const { return session_id_; }
    const ds5e_challenge& board_info() const { return board_info_; }  // the latest CHALLENGE
    const ds5e_opened&    granted() const { return granted_; }        // the OPENED of this session

    uint32_t     rx_dropped() const { return rx_dropped_; }
    Drop         last_drop() const { return last_drop_; }
    wire::Result last_wire_error() const { return last_wire_error_; }
    uint32_t     tx_overflows() const { return tx_overflows_; }
    uint32_t     events_lost() const { return events_lost_; }

private:
    enum class Phase : uint8_t { Off, WaitChallenge, WaitOpened, Live };

    void handle_challenge(const uint8_t* body, size_t size, uint32_t now_us);
    void handle_opened(const wire::Header& h, const uint8_t* body, size_t size, uint32_t now_us);
    void handle_report(const wire::Header& h, const uint8_t* body, size_t size, uint32_t now_us);
    uint32_t retry_interval_us() const;
    void send_hello(uint32_t now_us);
    void send_state(uint32_t now_us);
    void set_link(Link link, uint32_t now_us);
    void push_event(const Event& e);
    void drop(Drop reason);
    void send(uint8_t type, uint32_t session_id, uint32_t seq, const void* body, size_t size);

    Endpoint     board_;
    Options      options_;
    NonceSource  nonces_;
    wire::Signer signer_;

    Ring<Transmit, kTransmitQueue> tx_;
    Ring<Event, kEventQueue>       events_;
    uint32_t tx_overflows_ = 0;
    uint32_t events_lost_ = 0;

    Link     link_ = Link::Idle;
    Phase    phase_ = Phase::Off;
    uint32_t retry_at_us_ = 0;
    uint8_t  attempts_ = 0;

    uint64_t       board_nonce_ = 0;
    uint64_t       host_nonce_ = 0;
    ds5e_challenge board_info_{};
    ds5e_opened    granted_{};

    uint32_t session_id_ = 0;
    uint32_t tx_seq_ = 0;
    uint32_t rx_seq_ = 0;

    uint32_t     rx_dropped_ = 0;
    Drop         last_drop_ = Drop::None;
    wire::Result last_wire_error_ = wire::Result::Ok;

    ds5e_state state_{};
    uint32_t   last_state_tx_us_ = 0;
    uint32_t   last_status_rx_us_ = 0;
};

}  // namespace ds5e
