// The host on its own, fed datagrams a board or an attacker could send. MIT License.
#include <vector>

#include "sim.hpp"
#include "test.hpp"

using namespace sim;

namespace {

constexpr uint32_t kMs = 1000;

bool keep(const Datagram& d, uint8_t lost_type) { return d.type() != lost_type; }

}  // namespace

TEST(host_rejects_opened_that_does_not_answer_its_open)
{
    Sim sim;
    sim.deliver = [](const Datagram& d) { return keep(d, DS5E_MSG_OPENED); };
    sim.host().start(sim.now);
    sim.run_for(0);
    const Datagram opened = sim.last(DS5E_MSG_OPENED);
    ds5e_opened body = opened.body<ds5e_opened>();

    ds5e_opened wrong = body;
    wrong.host_nonce ^= 1;
    sim.inject(kBoardAt, kHostAt, encode(DS5E_MSG_OPENED, opened.session_id(), 0, wrong));
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::NonceMismatch);
    wrong = body;
    wrong.board_nonce ^= 1;
    sim.inject(kBoardAt, kHostAt, encode(DS5E_MSG_OPENED, opened.session_id(), 0, wrong));
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::NonceMismatch);
    sim.inject(kBoardAt, kHostAt, encode(DS5E_MSG_OPENED, 0, 0, body));
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::NonceMismatch);
    CHECK_EQ(sim.host().link(), Link::Handshaking);

    sim.inject(kBoardAt, kHostAt, opened.bytes);
    CHECK_EQ(sim.host().link(), Link::Live);
    CHECK_EQ(sim.board->input_state(), DS5E_INPUT_LIVE);  // the first STATE went straight out
}

TEST(host_checks_the_challenge)
{
    Sim sim;
    sim.deliver = [](const Datagram& d) { return d.to != kBoardAt; };  // the board stays silent
    sim.host().start(sim.now);
    sim.pump();

    ds5e_challenge c{};
    c.board_nonce = 77;
    c.auth_mode = DS5E_AUTH_HMAC_SHA256;
    c.min_version = 2;
    c.max_version = 3;
    sim.inject(kBoardAt, kHostAt, encode(DS5E_MSG_CHALLENGE, 0, 0, c, false));
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::Incompatible);
    CHECK_EQ(sim.host().board_info().min_version, 2u);
    CHECK_EQ(sim.count(DS5E_MSG_OPEN), 0u);

    c.auth_mode = 7;  // unknown
    c.min_version = 1;
    sim.inject(kBoardAt, kHostAt, encode(DS5E_MSG_CHALLENGE, 0, 0, c, false));
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::Incompatible);

    c.auth_mode = DS5E_AUTH_HMAC_SHA256;  // versions 1..3 overlap
    sim.inject(kBoardAt, kHostAt, encode(DS5E_MSG_CHALLENGE, 0, 0, c, false));
    CHECK_EQ(sim.count(DS5E_MSG_OPEN), 1u);
    CHECK_EQ(sim.last(DS5E_MSG_OPEN).body<ds5e_open>().board_nonce, 77u);

    // A second CHALLENGE while waiting for OPENED is not expected.
    sim.inject(kBoardAt, kHostAt, encode(DS5E_MSG_CHALLENGE, 0, 0, c, false));
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::UnexpectedType);
    CHECK_EQ(sim.count(DS5E_MSG_OPEN), 1u);
}

TEST(host_open_retry_slows_down_once_unreachable)
{
    // The board answers HELLO but every OPENED is lost.
    Sim sim;
    const uint32_t t0 = sim.now;
    sim.deliver = [](const Datagram& d) { return keep(d, DS5E_MSG_OPENED); };
    sim.host().start(sim.now);
    sim.run_for(3500 * kMs);
    const std::vector<Datagram> opens = sim.sent(DS5E_MSG_OPEN);
    const uint32_t expected[] = {0, 200, 400, 600, 800, 1000, 2000, 3000};
    CHECK_EQ(opens.size(), sizeof expected / sizeof expected[0]);
    for (size_t i = 0; i < opens.size() && i < sizeof expected / sizeof expected[0]; ++i)
        CHECK_EQ(opens[i].at_us - t0, expected[i] * kMs);
    CHECK_EQ(sim.host().link(), Link::Unreachable);
}

TEST(host_drops_reports_it_cannot_trust)
{
    Sim sim;
    sim.start_session();
    const Datagram status = sim.last(DS5E_MSG_STATUS);
    sim.run_for(60 * kMs);

    sim.inject(kBoardAt, kHostAt, status.bytes);  // a duplicate
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::StaleSeq);
    sim.inject(kOtherAt, kHostAt, status.bytes);  // from elsewhere
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::WrongSource);

    ds5e_status st{};
    sim.inject(kBoardAt, kHostAt, encode(DS5E_MSG_STATUS, sim.host().session_id() + 1, 1000, st));
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::UnknownSession);

    std::vector<uint8_t> forged = encode(DS5E_MSG_STATUS, sim.host().session_id(), 1000, st);
    forged[20] ^= 1;
    sim.inject(kBoardAt, kHostAt, forged);
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::Malformed);
    CHECK_EQ(sim.host().last_wire_error(), ds5e::wire::Result::BadTag);

    // RESYNC is untagged: it counts only for the session in use.
    sim.inject(kBoardAt, kHostAt, encode_bytes(DS5E_MSG_RESYNC, sim.host().session_id() ^ 0x5A5A, 0, nullptr, 0, false));
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::UnknownSession);
    CHECK_EQ(sim.host().link(), Link::Live);

    // A message meant for boards.
    sim.inject(kBoardAt, kHostAt, encode(DS5E_MSG_STATE, sim.host().session_id(), 1000, neutral_state()));
    CHECK_EQ(sim.host().last_wire_error(), ds5e::wire::Result::WrongDirection);
}

TEST(host_ignores_reports_outside_a_session)
{
    Sim sim;
    ds5e_status st{};
    sim.inject(kBoardAt, kHostAt, encode(DS5E_MSG_STATUS, 5, 1, st));
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::UnexpectedType);
    sim.inject(kBoardAt, kHostAt, encode_bytes(DS5E_MSG_RESYNC, 5, 0, nullptr, 0, false));
    CHECK_EQ(sim.host().last_drop(), ds5e::Drop::UnexpectedType);
    CHECK_EQ(sim.host().link(), Link::Idle);
    CHECK(sim.events().empty());
}

TEST(host_state_before_the_session_goes_out_when_it_opens)
{
    Sim sim;
    ds5e_state s = neutral_state();
    s.buttons = DS5E_BTN_L1;
    sim.host().set_state(s, sim.now);
    sim.pump();
    CHECK(sim.log.empty());
    sim.start_session();
    CHECK_EQ(sim.board->input().buttons, DS5E_BTN_L1);
}

TEST(host_event_queue_keeps_the_newest)
{
    Sim sim;
    sim.start_session();
    sim.events().clear();
    // Feed STATUS without draining events.
    uint32_t seq = 100;
    const uint32_t extra = 5;
    for (uint32_t i = 0; i < ds5e::HostSession::kEventQueue + extra; ++i) {
        ds5e_status st{};
        st.board_time_us = i;
        const std::vector<uint8_t> d = encode(DS5E_MSG_STATUS, sim.host().session_id(), ++seq, st);
        sim.host().handle_datagram(kBoardAt, d.data(), d.size(), sim.now);
    }
    CHECK_EQ(sim.host().events_lost(), extra);
    Event e;
    CHECK(sim.host().poll_event(e));
    CHECK_EQ(e.status.board_time_us, extra);
}
