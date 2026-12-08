// Board side of the ds5e session protocol (spec §6–§9). MIT License.
//
// Sans-IO: no sockets, clocks, threads or random numbers. The firmware hands in datagrams and the
// time, sends what poll_transmit() returns, calls handle_timeout() once poll_timeout() is reached,
// and reads input() for the USB side. Nonces and session ids are derived from the seed given at
// construction.
#pragma once

#include <cstddef>
#include <cstdint>

#include "ds5e/nonce.hpp"
#include "ds5e/output_state.hpp"
#include "ds5e/protocol.h"
#include "ds5e/types.hpp"
#include "ds5e/wire.hpp"

namespace ds5e {

struct BoardIdentity {
    uint64_t board_id = 0;
    uint32_t firmware_version = 0;
    char     label[DS5E_LABEL_SIZE] = {};
};

// The USB side's view, reported in CHALLENGE flags and STATUS.
struct BoardHealth {
    uint8_t  usb_state = DS5E_USB_DETACHED;
    uint8_t  pad_state = DS5E_PAD_ABSENT;
    uint16_t poll_interval_us = 0;
    uint32_t ctl_forwarded = 0;
    uint32_t ctl_failed = 0;
};

class BoardSession {
public:
    static constexpr size_t kTransmitQueue = 8;

    // seed: fresh entropy at every boot (see NonceSource). Starts in development mode.
    BoardSession(const BoardIdentity& identity, const uint8_t seed[NonceSource::kSeedSize]);

    void set_key(const uint8_t key[DS5E_KEY_SIZE]);  // authenticated mode; ends any session
    void set_development_mode();                      // tags ignored (spec §10); ends any session

    // ---- Inputs. Every call carries the current time.
    void handle_datagram(const Endpoint& from, const uint8_t* data, size_t length, uint32_t now_us);
    void handle_timeout(uint32_t now_us);  // failsafe, STATUS and FEEDBACK
    void set_health(const BoardHealth& health, uint32_t now_us);  // a USB reset clears the output state
    void set_output_report(const uint8_t* report, size_t length, uint32_t now_us);  // from the console, merged
    void set_haptics(uint8_t left, uint8_t right, uint32_t now_us);
    void note_state_sent(uint32_t now_us);  // an input report carrying input() went to the console

    // ---- Outputs
    bool poll_transmit(Transmit& out);               // the next datagram to send, oldest first
    bool poll_timeout(uint32_t& deadline_us) const;  // false: nothing is timed until the next input

    // What the USB side presents now: neutral unless a live STATE is in force.
    const ds5e_state& input() const { return input_; }
    uint8_t input_state() const { return input_state_; }

    bool            session_active() const { return session_id_ != 0; }
    uint32_t        session_id() const { return session_id_; }
    const Endpoint& session_host() const { return host_; }
    uint32_t        subscriptions() const { return subscribe_; }
    uint16_t        failsafe_ms() const { return failsafe_ms_; }

    uint32_t     rx_dropped() const { return rx_dropped_; }
    Drop         last_drop() const { return last_drop_; }
    wire::Result last_wire_error() const { return last_wire_error_; }
    uint32_t     tx_overflows() const { return tx_overflows_; }

private:
    static constexpr size_t kResyncSources = 4;

    struct Challenge {
        uint64_t nonce = 0;
        uint32_t issued_us = 0;
        bool     valid = false;
    };
    struct RecentSource {
        Endpoint who;
        uint32_t at_us = 0;
        bool     valid = false;
    };

    void handle_hello(const Endpoint& from, uint32_t now_us);
    void handle_open(const Endpoint& from, const uint8_t* body, size_t size, uint32_t now_us);
    void handle_state(const wire::Header& h, const Endpoint& from, const uint8_t* body, size_t size,
                      uint32_t now_us);
    void handle_close(const wire::Header& h, const Endpoint& from, uint32_t now_us);
    bool accept_session_message(const wire::Header& h, const Endpoint& from, uint32_t now_us);
    void send_resync(const Endpoint& to, uint32_t unknown_session, uint32_t now_us);
    void send_status(uint32_t now_us);
    void send_feedback(uint32_t now_us);
    bool next_tx_seq(uint32_t& seq);
    void schedule_status(uint32_t now_us);
    void schedule_feedback(uint32_t now_us);
    uint32_t failsafe_deadline() const;
    void end_session();
    void set_input_state(uint8_t state, uint32_t now_us);
    void drop(Drop reason);
    void send(const Endpoint& to, uint8_t type, uint32_t session_id, uint32_t seq, const void* body,
              size_t size);

    BoardIdentity identity_;
    NonceSource   nonces_;
    wire::Signer  signer_;
    Ring<Transmit, kTransmitQueue> tx_;
    uint32_t      tx_overflows_ = 0;

    Challenge    challenges_[DS5E_NONCES_OUTSTANDING];
    uint8_t      next_challenge_ = 0;
    uint32_t     discovery_window_us_ = 0;
    uint8_t      discovery_count_ = 0;
    RecentSource resync_sources_[kResyncSources];
    uint8_t      next_resync_source_ = 0;

    uint32_t session_id_ = 0;
    uint32_t previous_session_id_ = 0;
    Endpoint host_;
    uint32_t subscribe_ = 0;
    uint16_t failsafe_ms_ = DS5E_FAILSAFE_DEFAULT_MS;
    uint32_t rx_seq_ = 0;
    uint32_t tx_seq_ = 0;
    uint32_t rx_accepted_ = 0;

    uint32_t     rx_dropped_ = 0;
    Drop         last_drop_ = Drop::None;
    wire::Result last_wire_error_ = wire::Result::Ok;

    ds5e_state input_{};
    uint8_t    input_state_ = DS5E_INPUT_NEUTRAL;
    uint32_t   state_seq_ = 0;
    uint32_t   state_host_time_us_ = 0;
    uint32_t   state_rx_us_ = 0;
    uint16_t   rx_to_usb_us_ = DS5E_RX_TO_USB_PENDING;

    BoardHealth   health_;
    uint32_t      next_status_us_ = 0;
    OutputState   output_;
    ds5e_feedback feedback_{};  // output_report and report_length: output_'s
    uint32_t      next_feedback_us_ = 0;
    uint32_t      feedback_ready_us_ = 0;  // a changed FEEDBACK waits until here (min gap)
};

}  // namespace ds5e
