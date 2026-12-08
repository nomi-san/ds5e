// Board side of the ds5e session protocol. MIT License.
#include "ds5e/board_session.hpp"

#include <cstring>

namespace ds5e {
namespace {

constexpr uint32_t kUsPerMs = 1000;
constexpr uint32_t kFeedbackBits = DS5E_SUB_FEEDBACK_REPORT | DS5E_SUB_FEEDBACK_HAPTICS;
constexpr uint32_t kSubscribeMask = DS5E_SUB_STATUS | kFeedbackBits;

uint16_t clamp_failsafe(uint16_t ms)
{
    if (ms == 0) return DS5E_FAILSAFE_DEFAULT_MS;
    if (ms < DS5E_FAILSAFE_MIN_MS) return DS5E_FAILSAFE_MIN_MS;
    if (ms > DS5E_FAILSAFE_MAX_MS) return DS5E_FAILSAFE_MAX_MS;
    return ms;
}

}  // namespace

BoardSession::BoardSession(const BoardIdentity& identity, const uint8_t seed[NonceSource::kSeedSize])
    : identity_(identity)
{
    nonces_.seed(seed);
    signer_.set_development();
    ds5e_state_set_neutral(&input_);
}

void BoardSession::set_key(const uint8_t key[DS5E_KEY_SIZE])
{
    end_session();
    signer_.set_key(key);
}

void BoardSession::set_development_mode()
{
    end_session();
    signer_.set_development();
}

void BoardSession::drop(Drop reason)
{
    ++rx_dropped_;
    last_drop_ = reason;
}

// ---- Datagrams --------------------------------------------------------------------------------

void BoardSession::handle_datagram(const Endpoint& from, const uint8_t* data, size_t length, uint32_t now_us)
{
    wire::Header h;
    const uint8_t* body = nullptr;
    size_t size = 0;
    const wire::Result r = wire::decode(data, length, wire::Direction::HostToBoard, signer_, h, body, size);
    if (r != wire::Result::Ok) {
        last_wire_error_ = r;
        drop(Drop::Malformed);
        return;
    }
    switch (h.type) {
    case DS5E_MSG_HELLO: handle_hello(from, now_us); break;
    case DS5E_MSG_OPEN: handle_open(from, body, size, now_us); break;
    case DS5E_MSG_STATE: handle_state(h, from, body, size, now_us); break;
    case DS5E_MSG_CLOSE: handle_close(h, from, now_us); break;
    default: drop(Drop::UnexpectedType); break;
    }
}

void BoardSession::handle_hello(const Endpoint& from, uint32_t now_us)
{
    // Discovery limit (spec §9): at most 20 answers per one-second window.
    if (now_us - discovery_window_us_ >= 1000 * kUsPerMs) {
        discovery_window_us_ = now_us;
        discovery_count_ = 0;
    }
    if (discovery_count_ >= DS5E_DISCOVERY_MAX_PER_SECOND) {
        drop(Drop::RateLimited);
        return;
    }
    ++discovery_count_;

    // The newest DS5E_NONCES_OUTSTANDING nonces stay valid; this one replaces the oldest.
    Challenge& slot = challenges_[next_challenge_];
    next_challenge_ = static_cast<uint8_t>((next_challenge_ + 1) % DS5E_NONCES_OUTSTANDING);
    slot.nonce = nonces_.next();
    slot.issued_us = now_us;
    slot.valid = true;

    ds5e_challenge c{};
    c.board_nonce = slot.nonce;
    c.board_id = identity_.board_id;
    c.firmware_version = identity_.firmware_version;
    c.min_version = DS5E_PROTOCOL_VERSION;
    c.max_version = DS5E_PROTOCOL_VERSION;
    c.auth_mode = signer_.development() ? DS5E_AUTH_NONE : DS5E_AUTH_HMAC_SHA256;
    c.flags = static_cast<uint8_t>((health_.usb_state == DS5E_USB_CONFIGURED ? DS5E_BOARD_CONSOLE_CONNECTED : 0u)
                                   | (health_.pad_state == DS5E_PAD_READY ? DS5E_BOARD_PAD_READY : 0u)
                                   | (session_active() ? DS5E_BOARD_SESSION_ACTIVE : 0u));
    memcpy(c.label, identity_.label, sizeof c.label);
    send(from, DS5E_MSG_CHALLENGE, 0, 0, &c, sizeof c);
}

void BoardSession::handle_open(const Endpoint& from, const uint8_t* body, size_t size, uint32_t now_us)
{
    ds5e_open o;
    if (!wire::read_body(body, size, o)) return;
    Challenge* match = nullptr;
    for (Challenge& c : challenges_) {
        if (c.valid && c.nonce == o.board_nonce) {
            match = &c;
            break;
        }
    }
    if (!match || now_us - match->issued_us > DS5E_NONCE_LIFETIME_MS * kUsPerMs) {
        if (match) match->valid = false;
        drop(Drop::StaleNonce);  // unknown, used or expired: a stale or replayed OPEN
        return;
    }
    match->valid = false;  // single use

    uint32_t id;
    do {
        id = static_cast<uint32_t>(nonces_.next());
    } while (id == 0 || id == session_id_ || id == previous_session_id_);
    if (session_id_) previous_session_id_ = session_id_;
    session_id_ = id;
    host_ = from;
    subscribe_ = o.subscribe & kSubscribeMask;
    failsafe_ms_ = clamp_failsafe(o.failsafe_ms);
    rx_seq_ = 0;
    tx_seq_ = 0;
    rx_accepted_ = 0;
    ds5e_state_set_neutral(&input_);
    input_state_ = DS5E_INPUT_NEUTRAL;
    state_seq_ = 0;
    state_host_time_us_ = 0;
    rx_to_usb_us_ = DS5E_RX_TO_USB_PENDING;
    next_status_us_ = now_us;  // the first STATUS and FEEDBACK follow OPENED at once
    next_feedback_us_ = now_us;
    feedback_ready_us_ = now_us;

    ds5e_opened reply{};
    reply.board_nonce = o.board_nonce;
    reply.host_nonce = o.host_nonce;
    reply.subscribe = subscribe_;
    reply.failsafe_ms = failsafe_ms_;
    reply.status_interval_ms = DS5E_STATUS_INTERVAL_MS;
    send(host_, DS5E_MSG_OPENED, session_id_, 0, &reply, sizeof reply);
}

bool BoardSession::accept_session_message(const wire::Header& h, const Endpoint& from, uint32_t now_us)
{
    if (h.session_id == 0 || h.session_id != session_id_) {
        drop(Drop::UnknownSession);
        send_resync(from, h.session_id, now_us);
        return false;
    }
    if (h.seq <= rx_seq_) {  // late or duplicate: the latest wins
        drop(Drop::StaleSeq);
        return false;
    }
    return true;
}

void BoardSession::handle_state(const wire::Header& h, const Endpoint& from, const uint8_t* body,
                                size_t size, uint32_t now_us)
{
    ds5e_state s;
    if (!wire::read_body(body, size, s) || !accept_session_message(h, from, now_us)) return;
    rx_seq_ = h.seq;
    if (s.hat > DS5E_HAT_RELEASED) s.hat = DS5E_HAT_RELEASED;
    input_ = s;
    state_seq_ = h.seq;
    state_host_time_us_ = s.host_time_us;
    state_rx_us_ = now_us;
    rx_to_usb_us_ = DS5E_RX_TO_USB_PENDING;
    ++rx_accepted_;
    set_input_state(DS5E_INPUT_LIVE, now_us);
}

void BoardSession::handle_close(const wire::Header& h, const Endpoint& from, uint32_t now_us)
{
    if (!accept_session_message(h, from, now_us)) return;
    end_session();
}

void BoardSession::send_resync(const Endpoint& to, uint32_t unknown_session, uint32_t now_us)
{
    RecentSource* slot = nullptr;
    for (RecentSource& r : resync_sources_) {
        if (r.valid && r.who == to) {
            slot = &r;
            break;
        }
    }
    if (slot) {
        if (now_us - slot->at_us < DS5E_RESYNC_MIN_GAP_MS * kUsPerMs) return;
    } else {
        slot = &resync_sources_[next_resync_source_];
        next_resync_source_ = static_cast<uint8_t>((next_resync_source_ + 1) % kResyncSources);
        slot->who = to;
        slot->valid = true;
    }
    slot->at_us = now_us;
    send(to, DS5E_MSG_RESYNC, unknown_session, 0, nullptr, 0);
}

void BoardSession::end_session()
{
    if (session_id_) previous_session_id_ = session_id_;
    session_id_ = 0;
    subscribe_ = 0;
    ds5e_state_set_neutral(&input_);
    input_state_ = DS5E_INPUT_NEUTRAL;
}

void BoardSession::set_input_state(uint8_t state, uint32_t now_us)
{
    if (input_state_ == state) return;
    input_state_ = state;
    schedule_status(now_us);
}

// ---- Timers -----------------------------------------------------------------------------------

uint32_t BoardSession::failsafe_deadline() const { return state_rx_us_ + failsafe_ms_ * kUsPerMs; }

void BoardSession::schedule_status(uint32_t now_us)
{
    if (session_id_) next_status_us_ = earlier(next_status_us_, now_us);
}

void BoardSession::schedule_feedback(uint32_t now_us)
{
    if (session_id_) next_feedback_us_ = earlier(next_feedback_us_, later(now_us, feedback_ready_us_));
}

bool BoardSession::poll_timeout(uint32_t& deadline_us) const
{
    if (!session_id_) return false;
    bool armed = false;
    auto consider = [&](uint32_t t) {
        deadline_us = armed ? earlier(deadline_us, t) : t;
        armed = true;
    };
    if (input_state_ == DS5E_INPUT_LIVE) consider(failsafe_deadline());
    if (subscribe_ & DS5E_SUB_STATUS) consider(next_status_us_);
    if (subscribe_ & kFeedbackBits) consider(next_feedback_us_);
    return armed;
}

void BoardSession::handle_timeout(uint32_t now_us)
{
    if (!session_id_) return;
    if (input_state_ == DS5E_INPUT_LIVE && time_reached(now_us, failsafe_deadline())) {
        ds5e_state_set_neutral(&input_);
        set_input_state(DS5E_INPUT_FAILSAFE, now_us);
    }
    if ((subscribe_ & DS5E_SUB_STATUS) && time_reached(now_us, next_status_us_)) send_status(now_us);
    if ((subscribe_ & kFeedbackBits) && time_reached(now_us, next_feedback_us_)) send_feedback(now_us);
}

bool BoardSession::next_tx_seq(uint32_t& seq)
{
    if (tx_seq_ == UINT32_MAX) {  // seq must not wrap (spec §6.2): end the session instead
        end_session();
        return false;
    }
    seq = ++tx_seq_;
    return true;
}

void BoardSession::send_status(uint32_t now_us)
{
    uint32_t seq;
    if (!next_tx_seq(seq)) return;
    ds5e_status st{};
    st.board_time_us = now_us;
    st.state_seq = state_seq_;
    st.state_host_time_us = state_host_time_us_;
    st.rx_to_usb_us = rx_to_usb_us_;
    st.poll_interval_us = health_.poll_interval_us;
    st.usb_state = health_.usb_state;
    st.pad_state = health_.pad_state;
    st.input_state = input_state_;
    st.rx_accepted = rx_accepted_;
    st.rx_dropped = rx_dropped_;
    st.ctl_forwarded = health_.ctl_forwarded;
    st.ctl_failed = health_.ctl_failed;
    send(host_, DS5E_MSG_STATUS, session_id_, seq, &st, sizeof st);
    next_status_us_ = now_us + DS5E_STATUS_INTERVAL_MS * kUsPerMs;
}

void BoardSession::send_feedback(uint32_t now_us)
{
    uint32_t seq;
    if (!next_tx_seq(seq)) return;
    ds5e_feedback f = feedback_;
    if (!(subscribe_ & DS5E_SUB_FEEDBACK_REPORT)) {
        f.report_length = 0;
        memset(f.output_report, 0, sizeof f.output_report);
    }
    if (!(subscribe_ & DS5E_SUB_FEEDBACK_HAPTICS)) {
        f.haptic_left = 0;
        f.haptic_right = 0;
    }
    send(host_, DS5E_MSG_FEEDBACK, session_id_, seq, &f, sizeof f);
    next_feedback_us_ = now_us + DS5E_FEEDBACK_REFRESH_MS * kUsPerMs;
    feedback_ready_us_ = now_us + DS5E_FEEDBACK_MIN_GAP_MS * kUsPerMs;
}

// ---- USB side ---------------------------------------------------------------------------------

void BoardSession::note_state_sent(uint32_t now_us)
{
    if (input_state_ != DS5E_INPUT_LIVE || rx_to_usb_us_ != DS5E_RX_TO_USB_PENDING) return;
    const uint32_t delay = now_us - state_rx_us_;
    rx_to_usb_us_ = static_cast<uint16_t>(delay < DS5E_RX_TO_USB_PENDING ? delay : DS5E_RX_TO_USB_PENDING - 1);
}

void BoardSession::set_health(const BoardHealth& health, uint32_t now_us)
{
    const bool changed = health.usb_state != health_.usb_state || health.pad_state != health_.pad_state;
    // Reset or unplugged by the console: a DualSense forgets what the console had set (spec §8.5).
    const bool usb_reset = health.usb_state != health_.usb_state
                           && (health.usb_state == DS5E_USB_DETACHED || health.usb_state == DS5E_USB_ATTACHED);
    health_ = health;
    if (changed) schedule_status(now_us);
    if (usb_reset && !output_.empty()) {
        output_.clear();
        memset(feedback_.output_report, 0, sizeof feedback_.output_report);
        feedback_.report_length = 0;
        if (subscribe_ & DS5E_SUB_FEEDBACK_REPORT) schedule_feedback(now_us);
    }
}

void BoardSession::set_output_report(const uint8_t* report, size_t length, uint32_t now_us)
{
    ++feedback_.output_count;
    // FEEDBACK carries what the console has set, merged across its reports (spec §8.5).
    if (!output_.merge(report, length)) return;
    memcpy(feedback_.output_report, output_.bytes(), sizeof feedback_.output_report);
    feedback_.report_length = static_cast<uint16_t>(sizeof feedback_.output_report);
    if (subscribe_ & DS5E_SUB_FEEDBACK_REPORT) schedule_feedback(now_us);
}

void BoardSession::set_haptics(uint8_t left, uint8_t right, uint32_t now_us)
{
    if (feedback_.haptic_left == left && feedback_.haptic_right == right) return;
    feedback_.haptic_left = left;
    feedback_.haptic_right = right;
    if (subscribe_ & DS5E_SUB_FEEDBACK_HAPTICS) schedule_feedback(now_us);
}

// ---- Output -----------------------------------------------------------------------------------

bool BoardSession::poll_transmit(Transmit& out) { return tx_.pop(out); }

void BoardSession::send(const Endpoint& to, uint8_t type, uint32_t session_id, uint32_t seq,
                        const void* body, size_t size)
{
    Transmit t;
    t.to = to;
    t.length = static_cast<uint16_t>(wire::encode(t.data, sizeof t.data, type, session_id, seq, body, size, &signer_));
    if (!t.length) return;
    if (tx_.size() == kTransmitQueue) ++tx_overflows_;  // the caller is not draining: drop the oldest
    tx_.push_overwrite(t);
}

}  // namespace ds5e
