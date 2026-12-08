// Discovery against boards on a simulated network. MIT License.
#include <cstring>
#include <memory>
#include <vector>

#include "ds5e/board_session.hpp"
#include "ds5e/discovery.hpp"
#include "sim.hpp"
#include "test.hpp"

using namespace ds5e;

namespace {

constexpr uint32_t kMs = 1000;
constexpr Endpoint kBroadcast{0xFFFFFFFFu, DS5E_DEFAULT_PORT};
constexpr Endpoint kHere{0x0A000002u, 40000};

struct Net {
    struct Node {
        Endpoint                      at;
        std::unique_ptr<BoardSession> board;
    };
    uint32_t          now = 5000000;
    Discovery         discovery;
    std::vector<Node> boards;
    bool              lose_hellos = false;
    size_t            hellos = 0;

    void add_board(uint32_t ip, uint64_t id)
    {
        uint8_t seed[NonceSource::kSeedSize] = {static_cast<uint8_t>(id)};
        BoardIdentity identity;
        identity.board_id = id;
        memcpy(identity.label, "rack", 4);
        Node n;
        n.at = Endpoint{ip, DS5E_DEFAULT_PORT};
        n.board = std::make_unique<BoardSession>(identity, seed);
        n.board->set_key(sim::test_key());
        boards.push_back(std::move(n));
    }

    void pump()
    {
        Transmit t;
        while (discovery.poll_transmit(t)) {
            ++hellos;
            if (lose_hellos) continue;
            for (Node& n : boards) {
                if (t.to == kBroadcast || t.to == n.at) n.board->handle_datagram(kHere, t.data, t.length, now);
            }
        }
        for (Node& n : boards) {
            while (n.board->poll_transmit(t)) {
                if (t.to == kHere) discovery.handle_datagram(n.at, t.data, t.length, now);
            }
        }
    }

    void run_for(uint32_t us)
    {
        const uint32_t end = now + us;
        pump();
        uint32_t d;
        while (discovery.poll_timeout(d) && time_reached(end, d)) {
            now = d;
            discovery.handle_timeout(now);
            pump();
        }
        now = end;
    }
};

}  // namespace

TEST(discovery_finds_every_board_once)
{
    Net net;
    net.add_board(0x0A000064u, 1);
    net.add_board(0x0A000065u, 2);
    net.add_board(0x0A000066u, 3);
    net.discovery.start(kBroadcast, net.now);
    net.run_for(1000 * kMs);
    CHECK_EQ(net.hellos, Discovery::kHellos);
    CHECK_EQ(net.discovery.found_count(), 3u);
    Discovery::Found f;
    uint64_t ids = 0;
    while (net.discovery.poll_found(f)) {
        ids |= 1ull << f.challenge.board_id;
        CHECK_EQ(f.from.ip, 0x0A000063u + static_cast<uint32_t>(f.challenge.board_id));
        CHECK(std::strncmp(f.challenge.label, "rack", DS5E_LABEL_SIZE) == 0);
    }
    CHECK_EQ(ids, 0xEu);
    CHECK(!net.discovery.poll_found(f));
    uint32_t deadline;
    CHECK(!net.discovery.poll_timeout(deadline));
}

TEST(discovery_repeats_hello_100ms_apart)
{
    Net net;
    net.lose_hellos = true;
    const uint32_t t0 = net.now;
    net.discovery.start(kBroadcast, net.now);
    net.pump();
    uint32_t deadline = 0;
    CHECK(net.discovery.poll_timeout(deadline));
    CHECK_EQ(deadline - t0, 100 * kMs);
    net.run_for(150 * kMs);
    CHECK_EQ(net.hellos, 2u);
    net.lose_hellos = false;
    net.add_board(0x0A000064u, 9);
    net.run_for(100 * kMs);  // the third HELLO gets through
    CHECK_EQ(net.hellos, 3u);
    CHECK_EQ(net.discovery.found_count(), 1u);
}

TEST(discovery_unicast_and_noise)
{
    Net net;
    net.add_board(0x0A000064u, 1);
    net.add_board(0x0A000065u, 2);
    net.discovery.start(Endpoint{0x0A000065u, DS5E_DEFAULT_PORT}, net.now);
    net.run_for(500 * kMs);
    CHECK_EQ(net.discovery.found_count(), 1u);

    // Anything but a CHALLENGE is ignored, an OPENED included.
    const std::vector<uint8_t> junk = sim::encode(DS5E_MSG_OPENED, 1, 0, ds5e_opened{});
    net.discovery.handle_datagram(Endpoint{0x0A000070u, 1}, junk.data(), junk.size(), net.now);
    const uint8_t garbage[3] = {1, 2, 3};
    net.discovery.handle_datagram(Endpoint{0x0A000070u, 1}, garbage, sizeof garbage, net.now);
    CHECK_EQ(net.discovery.ignored(), 2u);
    CHECK_EQ(net.discovery.found_count(), 1u);
}
