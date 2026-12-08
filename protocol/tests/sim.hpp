// A simulated network and clock for session tests: hosts and a board exchange datagrams with no
// latency, and the clock jumps from deadline to deadline (or ticks). MIT License.
#pragma once

#include <cstring>
#include <functional>
#include <memory>
#include <vector>

#include "ds5e/board_session.hpp"
#include "ds5e/host_session.hpp"

namespace sim {

using ds5e::BoardSession;
using ds5e::Endpoint;
using ds5e::HostSession;
using Link = ds5e::HostSession::Link;
using Event = ds5e::HostSession::Event;

constexpr Endpoint kBoardAt{0x0A000064u, 9555};
constexpr Endpoint kHostAt{0x0A000002u, 50000};
constexpr Endpoint kOtherAt{0x0A000003u, 50001};

const uint8_t* test_key();  // 0x00 .. 0x1f, the key every keyed node uses

struct Datagram {
    uint32_t             at_us = 0;
    Endpoint             from;
    Endpoint             to;
    std::vector<uint8_t> bytes;

    uint8_t  type() const { return bytes.size() > 5 ? bytes[5] : 0; }
    uint32_t session_id() const { return le32(8); }
    uint32_t seq() const { return le32(12); }
    bool     zero_tag() const;

    template <typename T>
    T body() const
    {
        T out{};
        if (bytes.size() >= DS5E_HEADER_SIZE + sizeof(T)) memcpy(&out, bytes.data() + DS5E_HEADER_SIZE, sizeof(T));
        return out;
    }

private:
    uint32_t le32(size_t at) const;
};

struct Config {
    uint32_t             start_us = 1000000;
    bool                 board_keyed = true;
    bool                 host_keyed = true;
    HostSession::Options options;
    uint8_t              board_seed = 0xB0;
    uint8_t              host_seed = 0xA0;
};

class Sim {
public:
    struct HostNode {
        Endpoint                     at;
        std::unique_ptr<HostSession> session;
        std::vector<Event>           events;
    };

    explicit Sim(const Config& config = Config());

    uint32_t                              now;
    std::unique_ptr<BoardSession>         board;
    std::vector<HostNode>                 hosts;
    std::vector<Datagram>                 log;      // every datagram sent, delivered or lost
    std::function<bool(const Datagram&)> deliver;  // empty: deliver everything; false: lose it

    HostSession&        host(size_t i = 0) { return *hosts[i].session; }
    std::vector<Event>& events(size_t i = 0) { return hosts[i].events; }
    HostNode&           add_host(const Endpoint& at, const HostSession::Options& options, uint8_t seed,
                                 bool keyed = true);
    void                reboot_board(uint8_t seed);

    void start_session();                          // host 0 starts and the handshake completes
    void pump();                                   // moves datagrams until every node is quiet
    void run_for(uint32_t duration_us);            // jumps from deadline to deadline (poll_timeout)
    void tick_for(uint32_t duration_us, uint32_t tick_us);  // calls handle_timeout every tick
    void inject(const Endpoint& from, const Endpoint& to, const std::vector<uint8_t>& bytes);

    std::vector<Datagram> sent(uint8_t type, size_t from_index = 0) const;
    size_t                count(uint8_t type, size_t from_index = 0) const;
    Datagram              last(uint8_t type) const;
    std::vector<uint8_t>  types(size_t from_index = 0) const;

private:
    void route(const Endpoint& from, const ds5e::Transmit& t);
    void deliver_to(const Endpoint& from, const Endpoint& to, const uint8_t* data, size_t length);
    void timeouts();

    Config config_;
};

// A datagram built like a peer would: keyed with test_key(), or with zero tags.
std::vector<uint8_t> encode_bytes(uint8_t type, uint32_t session_id, uint32_t seq, const void* body, size_t size,
                                  bool keyed = true);

template <typename T>
std::vector<uint8_t> encode(uint8_t type, uint32_t session_id, uint32_t seq, const T& body, bool keyed = true)
{
    return encode_bytes(type, session_id, seq, &body, sizeof body, keyed);
}

std::vector<uint8_t> hello();
ds5e_state           neutral_state();

}  // namespace sim
