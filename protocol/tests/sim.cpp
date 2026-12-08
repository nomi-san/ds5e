// Simulated network and clock for the session tests. MIT License.
#include "sim.hpp"

#include "ds5e/wire.hpp"
#include "test.hpp"

namespace sim {
namespace {

void fill_seed(uint8_t (&seed)[ds5e::NonceSource::kSeedSize], uint8_t value)
{
    for (size_t i = 0; i < sizeof seed; ++i) seed[i] = static_cast<uint8_t>(value + i);
}

}  // namespace

const uint8_t* test_key()
{
    static uint8_t key[DS5E_KEY_SIZE];
    for (size_t i = 0; i < sizeof key; ++i) key[i] = static_cast<uint8_t>(i);
    return key;
}

bool Datagram::zero_tag() const
{
    if (bytes.size() < DS5E_TAG_SIZE) return false;
    for (size_t i = bytes.size() - DS5E_TAG_SIZE; i < bytes.size(); ++i) {
        if (bytes[i]) return false;
    }
    return true;
}

uint32_t Datagram::le32(size_t at) const
{
    uint32_t v = 0;
    if (bytes.size() >= at + 4) memcpy(&v, bytes.data() + at, 4);
    return v;
}

Sim::Sim(const Config& config) : now(config.start_us), config_(config)
{
    reboot_board(config.board_seed);
    add_host(kHostAt, config.options, config.host_seed, config.host_keyed);
}

Sim::HostNode& Sim::add_host(const Endpoint& at, const HostSession::Options& options, uint8_t seed, bool keyed)
{
    uint8_t s[ds5e::NonceSource::kSeedSize];
    fill_seed(s, seed);
    HostNode node;
    node.at = at;
    node.session = std::make_unique<HostSession>(kBoardAt, options, s);
    if (keyed) node.session->set_key(test_key());
    hosts.push_back(std::move(node));
    return hosts.back();
}

void Sim::reboot_board(uint8_t seed)
{
    uint8_t s[ds5e::NonceSource::kSeedSize];
    fill_seed(s, seed);
    ds5e::BoardIdentity id;
    id.board_id = 0x0102030405060708ull;
    id.firmware_version = 0x000100;
    memcpy(id.label, "bench-1", 7);
    board = std::make_unique<BoardSession>(id, s);
    if (config_.board_keyed) board->set_key(test_key());
}

void Sim::start_session()
{
    host().start(now);
    run_for(0);
}

void Sim::route(const Endpoint& from, const ds5e::Transmit& t)
{
    Datagram d;
    d.at_us = now;
    d.from = from;
    d.to = t.to;
    d.bytes.assign(t.data, t.data + t.length);
    log.push_back(d);
    if (deliver && !deliver(d)) return;
    deliver_to(from, t.to, t.data, t.length);
}

void Sim::deliver_to(const Endpoint& from, const Endpoint& to, const uint8_t* data, size_t length)
{
    if (to == kBoardAt) {
        board->handle_datagram(from, data, length, now);
        return;
    }
    for (HostNode& h : hosts) {
        if (h.at == to) {
            h.session->handle_datagram(from, data, length, now);
            return;
        }
    }
}

void Sim::pump()
{
    for (int round = 0; round < 100; ++round) {
        bool moved = false;
        ds5e::Transmit t;
        for (size_t i = 0; i < hosts.size(); ++i) {
            while (hosts[i].session->poll_transmit(t)) {
                moved = true;
                route(hosts[i].at, t);
            }
        }
        while (board->poll_transmit(t)) {
            moved = true;
            route(kBoardAt, t);
        }
        for (HostNode& h : hosts) {
            Event e;
            while (h.session->poll_event(e)) h.events.push_back(e);
        }
        if (!moved) return;
    }
    CHECK(!"pump: the nodes keep sending");
}

void Sim::timeouts()
{
    for (HostNode& h : hosts) h.session->handle_timeout(now);
    board->handle_timeout(now);
    pump();
}

void Sim::run_for(uint32_t duration_us)
{
    const uint32_t end = now + duration_us;
    pump();
    int spins = 0;
    for (;;) {
        bool armed = false;
        uint32_t next = 0;
        uint32_t d = 0;
        for (HostNode& h : hosts) {
            if (h.session->poll_timeout(d)) {
                next = armed ? ds5e::earlier(next, d) : d;
                armed = true;
            }
        }
        if (board->poll_timeout(d)) {
            next = armed ? ds5e::earlier(next, d) : d;
            armed = true;
        }
        if (!armed || !ds5e::time_reached(end, next)) {
            now = end;
            return;
        }
        if (ds5e::time_reached(now, next)) {  // due now (or overdue)
            if (++spins > 50) {
                CHECK(!"run_for: a deadline does not move after handle_timeout");
                now = end;
                return;
            }
            next = now;
        } else {
            spins = 0;
        }
        now = next;
        timeouts();
    }
}

void Sim::tick_for(uint32_t duration_us, uint32_t tick_us)
{
    // Runs handle_timeout() at every tick without asking poll_timeout(), repeating while datagrams
    // flow: one can make something else due at the same instant.
    auto settle = [this] {
        for (int round = 0;; ++round) {
            const size_t before = log.size();
            timeouts();
            if (log.size() == before) return;
            if (round > 50) {
                CHECK(!"tick_for: the nodes keep sending");
                return;
            }
        }
    };
    pump();
    settle();
    for (uint32_t elapsed = 0; elapsed < duration_us; elapsed += tick_us) {
        now += tick_us;
        settle();
    }
}

void Sim::inject(const Endpoint& from, const Endpoint& to, const std::vector<uint8_t>& bytes)
{
    deliver_to(from, to, bytes.data(), bytes.size());
    pump();
}

std::vector<Datagram> Sim::sent(uint8_t type, size_t from_index) const
{
    std::vector<Datagram> out;
    for (size_t i = from_index; i < log.size(); ++i) {
        if (log[i].type() == type) out.push_back(log[i]);
    }
    return out;
}

size_t Sim::count(uint8_t type, size_t from_index) const { return sent(type, from_index).size(); }

Datagram Sim::last(uint8_t type) const
{
    for (size_t i = log.size(); i-- > 0;) {
        if (log[i].type() == type) return log[i];
    }
    CHECK(!"last: no datagram of that type");
    return Datagram();
}

std::vector<uint8_t> Sim::types(size_t from_index) const
{
    std::vector<uint8_t> out;
    for (size_t i = from_index; i < log.size(); ++i) out.push_back(log[i].type());
    return out;
}

std::vector<uint8_t> encode_bytes(uint8_t type, uint32_t session_id, uint32_t seq, const void* body, size_t size, bool keyed)
{
    ds5e::wire::Signer signer;
    if (keyed) signer.set_key(test_key());
    std::vector<uint8_t> out(DS5E_MAX_DATAGRAM);
    out.resize(ds5e::wire::encode(out.data(), out.size(), type, session_id, seq, body, size, &signer));
    return out;
}

std::vector<uint8_t> hello()
{
    ds5e_hello h{};
    h.min_version = DS5E_PROTOCOL_VERSION;
    h.max_version = DS5E_PROTOCOL_VERSION;
    return encode(DS5E_MSG_HELLO, 0, 0, h);
}

ds5e_state neutral_state()
{
    ds5e_state s;
    ds5e_state_set_neutral(&s);
    return s;
}

}  // namespace sim
