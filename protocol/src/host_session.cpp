// Host side of the ds5e session protocol. MIT License.
#include "ds5e/host_session.hpp"

#include <cstring>

namespace ds5e {
namespace {

constexpr uint32_t kUsPerMs = 1000;
constexpr uint32_t kSubscribeMask = DS5E_SUB_STATUS | DS5E_SUB_FEEDBACK_REPORT | DS5E_SUB_FEEDBACK_HAPTICS;

bool same_input(const ds5e_state& a, const ds5e_state& b)
{
    // Everything but the timestamp.
    return memcmp(reinterpret_cast<const uint8_t*>(&a) + sizeof a.host_time_us,
                  reinterpret_cast<const uint8_t*>(&b) + sizeof b.host_time_us,
                  sizeof a - sizeof a.host_time_us) == 0;
}

}  // namespace

HostSession::HostSession(const Endpoint& board, const Options& options, const uint8_t seed[NonceSource::kSeedSize])
    : board_(board), options_(options)
{
    // STATUS keeps the link alive (spec §6.2); bits this version does not know stay 0.
    options_.subscribe = (options_.subscribe | DS5E_SUB_STATUS) & kSubscribeMask;
    nonces_.seed(seed);
    signer_.set_development();
    ds5e_state_set_neutral(&state_);
}

void HostSession::set_key(const uint8_t key[DS5E_KEY_SIZE]) { signer_.set_key(key); }

void HostSession::set_development_mode() { signer_.set_development(); }

void HostSession::drop(Drop reason)
{
    ++rx_dropped_;
    last_drop_ = reason;
}

void HostSession::push_event(const Event& e)
{
    if (events_.size() == kEventQueue) ++events_lost_;  // the caller is not draining: drop the oldest
    events_.push_overwrite(e);
}

void HostSession::set_link(Link link, uint32_t now_us)
{
    if (link_ == link) return;
    link_ = link;
    Event e;
    e.kind = Event::Kind::Link;
    e.at_us = now_us;
    e.link = link;
    push_event(e);
}

// ---- Commands ---------------------------------------------------------------------------------

void HostSession::start(uint32_t now_us)
{
    session_id_ = 0;
    attempts_ = 1;
    set_link(Link::Handshaking, now_us);
    send_hello(now_us);
}

void HostSession::stop(uint32_t now_us)
{
    if (phase_ == Phase::Live && tx_seq_ != UINT32_MAX) send(DS5E_MSG_CLOSE, session_id_, ++tx_seq_, nullptr, 0);
    phase_ = Phase::Off;
    session_id_ = 0;
    set_link(Link::Idle, now_us);
}

void HostSession::set_state(const ds5e_state& state, uint32_t now_us)
{
    if (same_input(state, state_)) return;
    state_ = state;
    if (phase_ == Phase::Live) send_state(now_us);
}

uint32_t HostSession::retry_interval_us() const
{
    // 200 ms per attempt; once the board is reported unreachable, one attempt per second.
    return (link_ == Link::Unreachable ? DS5E_HANDSHAKE_SLOW_RETRY_MS : DS5E_HANDSHAKE_RETRY_MS) * kUsPerMs;
}

void HostSession::send_hello(uint32_t now_us)
{
    ds5e_hello hello{};
    hello.min_version = DS5E_PROTOCOL_VERSION;
    hello.max_version = DS5E_PROTOCOL_VERSION;
    send(DS5E_MSG_HELLO, 0, 0, &hello, sizeof hello);
    phase_ = Phase::WaitChallenge;
    retry_at_us_ = now_us + retry_interval_us();
}

void HostSession::send_state(uint32_t now_us)
{
    if (tx_seq_ == UINT32_MAX) {  // seq must not wrap (spec §6.2): open a new session
        start(now_us);
        return;
    }
    state_.host_time_us = now_us;
    send(DS5E_MSG_STATE, session_id_, ++tx_seq_, &state_, sizeof state_);
    last_state_tx_us_ = now_us;
}

// ---- Timers -----------------------------------------------------------------------------------

bool HostSession::poll_timeout(uint32_t& deadline_us) const
{
    switch (phase_) {
    case Phase::Off:
        return false;
    case Phase::WaitChallenge:
    case Phase::WaitOpened:
        deadline_us = retry_at_us_;
        return true;
    case Phase::Live:
        deadline_us = earlier(last_status_rx_us_ + DS5E_LINK_TIMEOUT_MS * kUsPerMs,
                              last_state_tx_us_ + DS5E_HEARTBEAT_MS * kUsPerMs);
        return true;
    }
    return false;
}

void HostSession::handle_timeout(uint32_t now_us)
{
    switch (phase_) {
    case Phase::Off:
        return;
    case Phase::WaitChallenge:
    case Phase::WaitOpened:
        if (!time_reached(now_us, retry_at_us_)) return;
        if (attempts_ < DS5E_HANDSHAKE_ATTEMPTS) {
            ++attempts_;
        } else {
            set_link(Link::Unreachable, now_us);
        }
        send_hello(now_us);
        return;
    case Phase::Live:
        if (time_reached(now_us, last_status_rx_us_ + DS5E_LINK_TIMEOUT_MS * kUsPerMs)) {
            start(now_us);  // the board went quiet: handshake again (spec §6.2)
            return;
        }
        if (time_reached(now_us, last_state_tx_us_ + DS5E_HEARTBEAT_MS * kUsPerMs)) send_state(now_us);
        return;
    }
}

// ---- Datagrams --------------------------------------------------------------------------------

void HostSession::handle_datagram(const Endpoint& from, const uint8_t* data, size_t length, uint32_t now_us)
{
    if (from != board_) {
        drop(Drop::WrongSource);
        return;
    }
    wire::Header h;
    const uint8_t* body = nullptr;
    size_t size = 0;
    const wire::Result r = wire::decode(data, length, wire::Direction::BoardToHost, signer_, h, body, size);
    if (r != wire::Result::Ok) {
        last_wire_error_ = r;
        drop(Drop::Malformed);
        return;
    }
    switch (h.type) {
    case DS5E_MSG_CHALLENGE:
        handle_challenge(body, size, now_us);
        return;
    case DS5E_MSG_OPENED:
        handle_opened(h, body, size, now_us);
        return;
    case DS5E_MSG_STATUS:
    case DS5E_MSG_FEEDBACK:
        handle_report(h, body, size, now_us);
        return;
    case DS5E_MSG_RESYNC:
        // Untagged: only a reason to handshake again, and only for the session in use (spec §6.3).
        if (phase_ != Phase::Live) {
            drop(Drop::UnexpectedType);
        } else if (h.session_id != session_id_) {
            drop(Drop::UnknownSession);
        } else {
            start(now_us);
        }
        return;
    default:
        drop(Drop::UnexpectedType);
        return;
    }
}

void HostSession::handle_challenge(const uint8_t* body, size_t size, uint32_t now_us)
{
    ds5e_challenge c;
    if (!wire::read_body(body, size, c)) return;
    if (phase_ != Phase::WaitChallenge) {
        drop(Drop::UnexpectedType);
        return;
    }
    board_info_ = c;
    const bool versions_overlap = c.min_version <= DS5E_PROTOCOL_VERSION && c.max_version >= DS5E_PROTOCOL_VERSION;
    // Both ends must agree on tags: a keyed host cannot read a development board's zero tags, and
    // a host without a key cannot sign for a board that checks them.
    const bool usable = c.auth_mode == DS5E_AUTH_HMAC_SHA256 ? !signer_.development()
                        : c.auth_mode == DS5E_AUTH_NONE      ? signer_.development() && options_.allow_development
                                                             : false;
    if (!versions_overlap || !usable) {
        drop(Drop::Incompatible);
        return;
    }
    board_nonce_ = c.board_nonce;
    host_nonce_ = nonces_.next();
    ds5e_open o{};
    o.board_nonce = board_nonce_;
    o.host_nonce = host_nonce_;
    o.subscribe = options_.subscribe;
    o.failsafe_ms = options_.failsafe_ms;
    send(DS5E_MSG_OPEN, 0, 0, &o, sizeof o);
    phase_ = Phase::WaitOpened;
    retry_at_us_ = now_us + retry_interval_us();
}

void HostSession::handle_opened(const wire::Header& h, const uint8_t* body, size_t size, uint32_t now_us)
{
    ds5e_opened o;
    if (!wire::read_body(body, size, o)) return;
    if (phase_ != Phase::WaitOpened) {
        drop(Drop::UnexpectedType);
        return;
    }
    if (o.board_nonce != board_nonce_ || o.host_nonce != host_nonce_ || h.session_id == 0) {
        drop(Drop::NonceMismatch);
        return;
    }
    granted_ = o;
    session_id_ = h.session_id;
    tx_seq_ = 0;
    rx_seq_ = 0;
    phase_ = Phase::Live;
    attempts_ = 0;
    last_status_rx_us_ = now_us;
    set_link(Link::Live, now_us);
    send_state(now_us);
}

void HostSession::handle_report(const wire::Header& h, const uint8_t* body, size_t size, uint32_t now_us)
{
    if (phase_ != Phase::Live) {
        drop(Drop::UnexpectedType);
        return;
    }
    if (h.session_id != session_id_) {
        drop(Drop::UnknownSession);
        return;
    }
    if (h.seq <= rx_seq_) {
        drop(Drop::StaleSeq);
        return;
    }
    Event e;
    e.at_us = now_us;
    if (h.type == DS5E_MSG_STATUS) {
        if (!wire::read_body(body, size, e.status)) return;
        e.kind = Event::Kind::Status;
        last_status_rx_us_ = now_us;
    } else {
        if (!wire::read_body(body, size, e.feedback)) return;
        e.kind = Event::Kind::Feedback;
    }
    rx_seq_ = h.seq;
    push_event(e);
}

// ---- Output -----------------------------------------------------------------------------------

bool HostSession::poll_transmit(Transmit& out) { return tx_.pop(out); }

bool HostSession::poll_event(Event& out) { return events_.pop(out); }

void HostSession::send(uint8_t type, uint32_t session_id, uint32_t seq, const void* body, size_t size)
{
    Transmit t;
    t.to = board_;
    t.length = static_cast<uint16_t>(wire::encode(t.data, sizeof t.data, type, session_id, seq, body, size, &signer_));
    if (!t.length) return;
    if (tx_.size() == kTransmitQueue) ++tx_overflows_;
    tx_.push_overwrite(t);
}

}  // namespace ds5e
