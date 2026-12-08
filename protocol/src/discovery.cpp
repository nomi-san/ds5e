// Finding boards (spec §9). MIT License.
#include "ds5e/discovery.hpp"

#include "ds5e/wire.hpp"

namespace ds5e {

void Discovery::start(const Endpoint& target, uint32_t now_us)
{
    target_ = target;
    hellos_sent_ = 0;
    send_hello(now_us);
}

void Discovery::send_hello(uint32_t now_us)
{
    ds5e_hello hello{};
    hello.min_version = DS5E_PROTOCOL_VERSION;
    hello.max_version = DS5E_PROTOCOL_VERSION;
    Transmit t;
    t.to = target_;
    t.length = static_cast<uint16_t>(
        wire::encode(t.data, sizeof t.data, DS5E_MSG_HELLO, 0, 0, &hello, sizeof hello, nullptr));
    tx_.push_overwrite(t);
    ++hellos_sent_;
    next_hello_us_ = now_us + kHelloSpacingMs * 1000;
}

void Discovery::handle_timeout(uint32_t now_us)
{
    if (hellos_sent_ < kHellos && time_reached(now_us, next_hello_us_)) send_hello(now_us);
}

bool Discovery::poll_timeout(uint32_t& deadline_us) const
{
    if (hellos_sent_ >= kHellos) return false;
    deadline_us = next_hello_us_;
    return true;
}

void Discovery::handle_datagram(const Endpoint& from, const uint8_t* data, size_t length, uint32_t now_us)
{
    // CHALLENGE is untagged, so any signer reads it.
    static const wire::Signer kUntagged;
    wire::Header h;
    const uint8_t* body = nullptr;
    size_t size = 0;
    ds5e_challenge c;
    if (wire::decode(data, length, wire::Direction::BoardToHost, kUntagged, h, body, size) != wire::Result::Ok
        || h.type != DS5E_MSG_CHALLENGE || !wire::read_body(body, size, c)) {
        ++ignored_;
        return;
    }
    for (size_t i = 0; i < found_count_; ++i) {
        if (found_[i].from == from && found_[i].challenge.board_id == c.board_id) return;  // answered again
    }
    if (found_count_ == kMaxFound) {
        ++ignored_;
        return;
    }
    Found& f = found_[found_count_++];
    f.from = from;
    f.challenge = c;
    f.at_us = now_us;
}

bool Discovery::poll_transmit(Transmit& out) { return tx_.pop(out); }

bool Discovery::poll_found(Found& out)
{
    if (reported_ == found_count_) return false;
    out = found_[reported_++];
    return true;
}

}  // namespace ds5e
