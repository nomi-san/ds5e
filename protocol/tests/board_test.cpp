// The board on its own, fed datagrams a host or an attacker could send. MIT License.
#include <cstring>
#include <vector>

#include "sim.hpp"
#include "test.hpp"

using namespace sim;

namespace {

constexpr uint32_t kMs = 1000;
constexpr Endpoint kStranger{0x0A000004u, 40000};

ds5e_open open_body(uint64_t board_nonce, uint64_t host_nonce = 0x55)
{
    ds5e_open o{};
    o.board_nonce = board_nonce;
    o.host_nonce = host_nonce;
    o.subscribe = DS5E_SUB_STATUS;
    return o;
}

// Sends HELLO from `from` and returns the nonce of the CHALLENGE it got.
uint64_t challenge(Sim& sim, const Endpoint& from)
{
    sim.inject(from, kBoardAt, hello());
    const Datagram c = sim.last(DS5E_MSG_CHALLENGE);
    CHECK(c.to == from);
    return c.body<ds5e_challenge>().board_nonce;
}

}  // namespace

TEST(board_challenge_describes_the_board)
{
    Sim sim;
    ds5e::BoardHealth health;
    health.usb_state = DS5E_USB_CONFIGURED;
    health.pad_state = DS5E_PAD_READY;
    sim.board->set_health(health, sim.now);
    challenge(sim, kStranger);
    ds5e_challenge c = sim.last(DS5E_MSG_CHALLENGE).body<ds5e_challenge>();
    CHECK_EQ(c.board_id, 0x0102030405060708ull);
    CHECK_EQ(c.firmware_version, 0x000100u);
    CHECK(c.min_version == 1 && c.max_version == 1);
    CHECK_EQ(c.auth_mode, DS5E_AUTH_HMAC_SHA256);
    CHECK_EQ(c.flags, DS5E_BOARD_CONSOLE_CONNECTED | DS5E_BOARD_PAD_READY);
    CHECK(std::strncmp(c.label, "bench-1", DS5E_LABEL_SIZE) == 0);
    CHECK(sim.last(DS5E_MSG_CHALLENGE).zero_tag());

    sim.start_session();
    challenge(sim, kStranger);
    c = sim.last(DS5E_MSG_CHALLENGE).body<ds5e_challenge>();
    CHECK_EQ(c.flags, DS5E_BOARD_CONSOLE_CONNECTED | DS5E_BOARD_PAD_READY | DS5E_BOARD_SESSION_ACTIVE);
}

TEST(board_nonce_lasts_5_seconds)
{
    Sim sim;
    uint64_t nonce = challenge(sim, kStranger);
    sim.run_for(5000 * kMs);
    sim.inject(kStranger, kBoardAt, encode(DS5E_MSG_OPEN, 0, 0, open_body(nonce)));
    CHECK(sim.board->session_active());
    CHECK(sim.board->session_host() == kStranger);
    CHECK(sim.last(DS5E_MSG_OPENED).to == kStranger);

    nonce = challenge(sim, kStranger);
    sim.run_for(5000 * kMs + 1);
    const uint32_t session = sim.board->session_id();
    sim.inject(kStranger, kBoardAt, encode(DS5E_MSG_OPEN, 0, 0, open_body(nonce)));
    CHECK_EQ(sim.board->last_drop(), ds5e::Drop::StaleNonce);
    CHECK_EQ(sim.board->session_id(), session);
}

TEST(board_keeps_the_newest_four_nonces)
{
    Sim sim;
    uint64_t nonces[5];
    for (uint64_t& n : nonces) n = challenge(sim, kStranger);
    for (size_t i = 0; i < 5; ++i) {
        for (size_t j = i + 1; j < 5; ++j) CHECK(nonces[i] != nonces[j]);
    }
    sim.inject(kStranger, kBoardAt, encode(DS5E_MSG_OPEN, 0, 0, open_body(nonces[0])));
    CHECK_EQ(sim.board->last_drop(), ds5e::Drop::StaleNonce);
    CHECK(!sim.board->session_active());
    sim.inject(kStranger, kBoardAt, encode(DS5E_MSG_OPEN, 0, 0, open_body(nonces[1])));
    CHECK(sim.board->session_active());

    // Each nonce opens one session only, and an OPEN replaces the session it finds.
    const uint32_t first = sim.board->session_id();
    sim.inject(kStranger, kBoardAt, encode(DS5E_MSG_OPEN, 0, 0, open_body(nonces[1])));
    CHECK_EQ(sim.board->last_drop(), ds5e::Drop::StaleNonce);
    sim.inject(kStranger, kBoardAt, encode(DS5E_MSG_OPEN, 0, 0, open_body(nonces[4], 0x66)));
    CHECK(sim.board->session_id() != first);
    CHECK(sim.board->session_id() != 0);
    const ds5e_opened o = sim.last(DS5E_MSG_OPENED).body<ds5e_opened>();
    CHECK_EQ(o.board_nonce, nonces[4]);
    CHECK_EQ(o.host_nonce, 0x66u);
}

TEST(board_resync_is_rate_limited_per_source)
{
    Sim sim;
    const std::vector<uint8_t> state = encode(DS5E_MSG_STATE, 0x1234, 1, neutral_state());
    sim.inject(kStranger, kBoardAt, state);
    CHECK_EQ(sim.count(DS5E_MSG_RESYNC), 1u);
    CHECK_EQ(sim.board->last_drop(), ds5e::Drop::UnknownSession);
    const Datagram r = sim.last(DS5E_MSG_RESYNC);
    CHECK(r.to == kStranger);
    CHECK_EQ(r.session_id(), 0x1234u);
    CHECK_EQ(r.bytes.size(), 32u);
    CHECK(r.zero_tag());

    sim.run_for(50 * kMs);
    sim.inject(kStranger, kBoardAt, state);
    CHECK_EQ(sim.count(DS5E_MSG_RESYNC), 1u);
    sim.inject(kOtherAt, kBoardAt, state);  // another source has its own allowance
    CHECK_EQ(sim.count(DS5E_MSG_RESYNC), 2u);
    sim.run_for(50 * kMs);
    sim.inject(kStranger, kBoardAt, state);
    CHECK_EQ(sim.count(DS5E_MSG_RESYNC), 3u);

    // CLOSE for an unknown session is answered the same way.
    sim.run_for(100 * kMs);
    sim.inject(kStranger, kBoardAt, encode_bytes(DS5E_MSG_CLOSE, 0x1234, 2, nullptr, 0));
    CHECK_EQ(sim.count(DS5E_MSG_RESYNC), 4u);
    CHECK_EQ(sim.board->rx_dropped(), 5u);
}

TEST(board_does_not_answer_forged_state_with_resync)
{
    Sim sim;
    std::vector<uint8_t> state = encode(DS5E_MSG_STATE, 0x1234, 1, neutral_state());
    state[40] ^= 1;
    sim.inject(kStranger, kBoardAt, state);
    CHECK_EQ(sim.count(DS5E_MSG_RESYNC), 0u);
    CHECK_EQ(sim.board->last_wire_error(), ds5e::wire::Result::BadTag);
}

TEST(board_discovery_limit)
{
    Sim sim;
    for (uint32_t i = 0; i < 25; ++i) sim.inject(Endpoint{0x0A0000C8u + i, 40000}, kBoardAt, hello());
    CHECK_EQ(sim.count(DS5E_MSG_CHALLENGE), DS5E_DISCOVERY_MAX_PER_SECOND);
    CHECK_EQ(sim.board->last_drop(), ds5e::Drop::RateLimited);
    CHECK_EQ(sim.board->rx_dropped(), 5u);
    sim.run_for(999 * kMs);
    sim.inject(kStranger, kBoardAt, hello());
    CHECK_EQ(sim.count(DS5E_MSG_CHALLENGE), DS5E_DISCOVERY_MAX_PER_SECOND);
    sim.run_for(1 * kMs);
    sim.inject(kStranger, kBoardAt, hello());
    CHECK_EQ(sim.count(DS5E_MSG_CHALLENGE), DS5E_DISCOVERY_MAX_PER_SECOND + 1);
}

TEST(board_hello_must_not_be_shorter_than_challenge)
{
    Sim sim;
    const uint8_t short_body[10] = {1, 1};
    sim.inject(kStranger, kBoardAt, encode_bytes(DS5E_MSG_HELLO, 0, 0, short_body, sizeof short_body));
    CHECK_EQ(sim.count(DS5E_MSG_CHALLENGE), 0u);
    CHECK_EQ(sim.board->last_wire_error(), ds5e::wire::Result::BodyTooShort);

    // Longer is fine (spec §11), and the answer is never larger than the question.
    const uint8_t long_body[60] = {1, 1};
    const std::vector<uint8_t> h = encode_bytes(DS5E_MSG_HELLO, 0, 0, long_body, sizeof long_body);
    sim.inject(kStranger, kBoardAt, h);
    CHECK_EQ(sim.count(DS5E_MSG_CHALLENGE), 1u);
    CHECK(sim.last(DS5E_MSG_CHALLENGE).bytes.size() <= hello().size());
}

TEST(board_drops_messages_meant_for_hosts)
{
    Sim sim;
    ds5e_challenge c{};
    sim.inject(kStranger, kBoardAt, encode(DS5E_MSG_CHALLENGE, 0, 0, c));
    CHECK_EQ(sim.board->last_drop(), ds5e::Drop::Malformed);
    CHECK_EQ(sim.board->last_wire_error(), ds5e::wire::Result::WrongDirection);
    CHECK(sim.log.empty());
}

TEST(board_accepts_state_from_any_address_but_reports_to_the_opener)
{
    Sim sim;
    sim.start_session();
    ds5e_state s = neutral_state();
    s.buttons = DS5E_BTN_OPTIONS;
    sim.inject(kStranger, kBoardAt, encode(DS5E_MSG_STATE, sim.board->session_id(), 100, s));
    CHECK_EQ(sim.board->input().buttons, DS5E_BTN_OPTIONS);  // the tag proves the key
    sim.run_for(50 * kMs);
    CHECK(sim.last(DS5E_MSG_STATUS).to == kHostAt);
}

TEST(board_set_key_ends_the_session)
{
    Sim sim;
    sim.start_session();
    sim.board->set_key(test_key());
    CHECK(!sim.board->session_active());
    CHECK_EQ(sim.board->input_state(), DS5E_INPUT_NEUTRAL);
}

TEST(board_transmit_queue_keeps_the_newest)
{
    Sim sim;
    const std::vector<uint8_t> h = hello();
    for (int i = 0; i < 10; ++i) sim.board->handle_datagram(kStranger, h.data(), h.size(), sim.now);
    CHECK_EQ(sim.board->tx_overflows(), 2u);
    ds5e::Transmit t;
    size_t n = 0;
    uint64_t first_nonce = 0;
    while (sim.board->poll_transmit(t)) {
        if (n++ == 0) memcpy(&first_nonce, t.data + DS5E_HEADER_SIZE, 8);
    }
    CHECK_EQ(n, ds5e::BoardSession::kTransmitQueue);

    // The survivors are the 3rd to the 10th CHALLENGE: the 3rd nonce of a fresh board.
    Sim fresh;
    challenge(fresh, kStranger);
    challenge(fresh, kStranger);
    CHECK_EQ(first_nonce, challenge(fresh, kStranger));
}
