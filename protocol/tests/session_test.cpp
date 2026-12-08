// Host and board sessions together on a simulated network (spec §6). MIT License.
#include <cstring>
#include <vector>

#include "sim.hpp"
#include "test.hpp"

using namespace sim;

namespace {

constexpr uint32_t kMs = 1000;

std::vector<uint8_t> expected_types(std::initializer_list<unsigned> types)
{
    std::vector<uint8_t> out;
    for (unsigned t : types) out.push_back(static_cast<uint8_t>(t));
    return out;
}

bool to_board(const Datagram& d) { return d.to == kBoardAt; }
bool to_host(const Datagram& d) { return d.to == kHostAt; }

ds5e_state pressed(uint32_t buttons)
{
    ds5e_state s = neutral_state();
    s.buttons = buttons;
    return s;
}

}  // namespace

TEST(session_handshake)
{
    Sim sim;
    const uint32_t t0 = sim.now;
    sim.start_session();

    CHECK(sim.types() == expected_types({DS5E_MSG_HELLO, DS5E_MSG_CHALLENGE, DS5E_MSG_OPEN, DS5E_MSG_OPENED,
                                         DS5E_MSG_STATE, DS5E_MSG_STATUS, DS5E_MSG_FEEDBACK}));
    for (const Datagram& d : sim.log) CHECK_EQ(d.at_us, t0);
    CHECK_EQ(sim.host().link(), Link::Live);
    CHECK(sim.board->session_active());
    CHECK(sim.board->session_host() == kHostAt);
    CHECK_EQ(sim.host().session_id(), sim.board->session_id());
    CHECK_EQ(sim.board->input_state(), DS5E_INPUT_LIVE);

    // Handshake messages carry seq 0; OPENED names the session; each side then counts from 1.
    CHECK_EQ(sim.last(DS5E_MSG_HELLO).session_id(), 0u);
    CHECK_EQ(sim.last(DS5E_MSG_OPEN).seq(), 0u);
    CHECK_EQ(sim.last(DS5E_MSG_OPENED).session_id(), sim.board->session_id());
    CHECK_EQ(sim.last(DS5E_MSG_OPENED).seq(), 0u);
    CHECK_EQ(sim.last(DS5E_MSG_STATE).seq(), 1u);
    CHECK_EQ(sim.last(DS5E_MSG_STATUS).seq(), 1u);
    CHECK_EQ(sim.last(DS5E_MSG_FEEDBACK).seq(), 2u);

    const ds5e_opened& granted = sim.host().granted();
    CHECK_EQ(granted.subscribe, DS5E_SUB_STATUS | DS5E_SUB_FEEDBACK_REPORT | DS5E_SUB_FEEDBACK_HAPTICS);
    CHECK_EQ(granted.failsafe_ms, DS5E_FAILSAFE_DEFAULT_MS);
    CHECK_EQ(granted.status_interval_ms, DS5E_STATUS_INTERVAL_MS);
    CHECK_EQ(sim.host().board_info().board_id, 0x0102030405060708ull);
    CHECK(std::strncmp(sim.host().board_info().label, "bench-1", DS5E_LABEL_SIZE) == 0);

    const std::vector<Event>& ev = sim.events();
    CHECK_EQ(ev.size(), 4u);
    if (ev.size() == 4) {
        CHECK(ev[0].kind == Event::Kind::Link && ev[0].link == Link::Handshaking);
        CHECK(ev[1].kind == Event::Kind::Link && ev[1].link == Link::Live);
        CHECK(ev[2].kind == Event::Kind::Status);
        CHECK_EQ(ev[2].status.input_state, DS5E_INPUT_LIVE);
        CHECK(ev[3].kind == Event::Kind::Feedback);
    }
    CHECK_EQ(sim.board->rx_dropped(), 0u);
    CHECK_EQ(sim.host().rx_dropped(), 0u);
}

TEST(session_state_changes_go_out_at_once)
{
    Sim sim;
    sim.start_session();
    sim.run_for(3 * kMs);

    ds5e_state s = pressed(DS5E_BTN_CROSS);
    s.lx = 0;
    sim.host().set_state(s, sim.now);
    sim.pump();
    const Datagram st = sim.last(DS5E_MSG_STATE);
    CHECK_EQ(st.at_us, sim.now);
    CHECK_EQ(st.seq(), 2u);
    CHECK_EQ(st.body<ds5e_state>().host_time_us, sim.now);
    CHECK_EQ(sim.board->input().buttons, DS5E_BTN_CROSS);
    CHECK_EQ(sim.board->input().lx, 0u);

    // The same input again, at another time, is not a change.
    const size_t states = sim.count(DS5E_MSG_STATE);
    sim.run_for(1 * kMs);
    sim.host().set_state(s, sim.now);
    sim.pump();
    CHECK_EQ(sim.count(DS5E_MSG_STATE), states);
}

TEST(session_heartbeat_every_8ms)
{
    Sim sim;
    sim.start_session();
    const size_t mark = sim.log.size();
    sim.run_for(80 * kMs);
    const std::vector<Datagram> states = sim.sent(DS5E_MSG_STATE, mark);
    CHECK_EQ(states.size(), 10u);
    uint32_t previous = sim.last(DS5E_MSG_OPENED).at_us;
    uint32_t seq = 1;
    for (const Datagram& d : states) {
        CHECK_EQ(d.at_us - previous, 8 * kMs);
        CHECK_EQ(d.seq(), ++seq);
        previous = d.at_us;
    }
}

TEST(session_status_every_50ms_feedback_every_second)
{
    Sim sim;
    sim.start_session();
    sim.run_for(1000 * kMs);
    const std::vector<Datagram> status = sim.sent(DS5E_MSG_STATUS);
    CHECK_EQ(status.size(), 21u);
    for (size_t i = 1; i < status.size(); ++i) CHECK_EQ(status[i].at_us - status[i - 1].at_us, 50 * kMs);
    const std::vector<Datagram> feedback = sim.sent(DS5E_MSG_FEEDBACK);
    CHECK_EQ(feedback.size(), 2u);
    if (feedback.size() == 2) CHECK_EQ(feedback[1].at_us - feedback[0].at_us, 1000 * kMs);

    // The board numbers STATUS and FEEDBACK together, one by one.
    uint32_t seq = 0;
    for (const Datagram& d : sim.log) {
        if (d.type() == DS5E_MSG_STATUS || d.type() == DS5E_MSG_FEEDBACK) CHECK_EQ(d.seq(), ++seq);
    }
    CHECK_EQ(sim.host().link(), Link::Live);
    CHECK_EQ(sim.count(DS5E_MSG_HELLO), 1u);
}

TEST(session_failsafe_goes_neutral_and_recovers)
{
    Sim sim;
    sim.start_session();
    const uint32_t t0 = sim.now;
    sim.host().set_state(pressed(DS5E_BTN_CROSS), sim.now);
    sim.run_for(20 * kMs);  // heartbeats at +8 and +16 ms
    sim.deliver = [](const Datagram& d) { return !to_board(d); };

    sim.run_for(95 * kMs);  // +115 ms
    CHECK_EQ(sim.board->input_state(), DS5E_INPUT_LIVE);
    CHECK_EQ(sim.board->input().buttons, DS5E_BTN_CROSS);
    sim.run_for(1 * kMs);  // +116 ms: 100 ms after the last STATE
    CHECK_EQ(sim.board->input_state(), DS5E_INPUT_FAILSAFE);
    CHECK_EQ(sim.board->input().buttons, 0u);
    CHECK(sim.board->session_active());
    const Datagram status = sim.last(DS5E_MSG_STATUS);
    CHECK_EQ(status.at_us, t0 + 116 * kMs);  // reported at once, not at the next period
    CHECK_EQ(status.body<ds5e_status>().input_state, DS5E_INPUT_FAILSAFE);
    CHECK_EQ(sim.host().link(), Link::Live);  // STATUS still reaches the host

    sim.deliver = nullptr;
    sim.run_for(8 * kMs);  // the heartbeat at +120 ms gets through
    CHECK_EQ(sim.board->input_state(), DS5E_INPUT_LIVE);
    CHECK_EQ(sim.board->input().buttons, DS5E_BTN_CROSS);
    CHECK_EQ(sim.last(DS5E_MSG_STATUS).at_us, t0 + 120 * kMs);
    CHECK_EQ(sim.last(DS5E_MSG_STATUS).body<ds5e_status>().input_state, DS5E_INPUT_LIVE);
}

TEST(session_failsafe_is_clamped)
{
    const struct {
        uint16_t asked, granted;
    } cases[] = {{0, 100}, {5, 20}, {20, 20}, {250, 250}, {1000, 1000}, {5000, 1000}};
    for (const auto& c : cases) {
        Config config;
        config.options.failsafe_ms = c.asked;
        Sim sim(config);
        sim.start_session();
        CHECK_EQ(sim.host().granted().failsafe_ms, c.granted);
        CHECK_EQ(sim.board->failsafe_ms(), c.granted);

        const uint32_t t0 = sim.now;
        sim.deliver = [](const Datagram& d) { return !to_board(d); };
        sim.run_for(c.granted * kMs - 1);
        CHECK_EQ(sim.board->input_state(), DS5E_INPUT_LIVE);
        sim.run_for(1);
        CHECK_EQ(sim.board->input_state(), DS5E_INPUT_FAILSAFE);
        CHECK_EQ(sim.now - t0, c.granted * kMs);
    }
}

TEST(session_link_timeout_runs_the_handshake_again)
{
    Sim sim;
    sim.start_session();
    const uint32_t t0 = sim.now;
    const uint32_t first_session = sim.host().session_id();
    sim.deliver = [](const Datagram& d) { return !to_host(d); };

    sim.run_for(499 * kMs);
    CHECK_EQ(sim.host().link(), Link::Live);
    const size_t mark = sim.log.size();
    sim.run_for(1 * kMs);  // 500 ms after the last STATUS that arrived
    CHECK_EQ(sim.host().link(), Link::Handshaking);
    CHECK_EQ(sim.count(DS5E_MSG_HELLO, mark), 1u);
    CHECK_EQ(sim.last(DS5E_MSG_HELLO).at_us, t0 + 500 * kMs);
    CHECK(sim.events().back().kind == Event::Kind::Link && sim.events().back().link == Link::Handshaking);

    sim.deliver = nullptr;
    sim.run_for(200 * kMs);  // the retry at +700 ms completes
    CHECK_EQ(sim.host().link(), Link::Live);
    CHECK_EQ(sim.last(DS5E_MSG_OPENED).at_us, t0 + 700 * kMs);
    CHECK(sim.host().session_id() != first_session);
    CHECK_EQ(sim.host().session_id(), sim.board->session_id());
}

TEST(session_unreachable_board)
{
    Sim sim;
    const uint32_t t0 = sim.now;
    sim.deliver = [](const Datagram&) { return false; };
    sim.host().start(sim.now);
    sim.run_for(3500 * kMs);

    const std::vector<Datagram> hellos = sim.sent(DS5E_MSG_HELLO);
    const uint32_t expected[] = {0, 200, 400, 600, 800, 1000, 2000, 3000};
    CHECK_EQ(hellos.size(), sizeof expected / sizeof expected[0]);
    for (size_t i = 0; i < hellos.size() && i < sizeof expected / sizeof expected[0]; ++i)
        CHECK_EQ(hellos[i].at_us - t0, expected[i] * kMs);
    CHECK_EQ(sim.host().link(), Link::Unreachable);
    CHECK_EQ(sim.events().size(), 2u);
    if (sim.events().size() == 2) {
        CHECK(sim.events()[0].link == Link::Handshaking && sim.events()[0].at_us == t0);
        CHECK(sim.events()[1].link == Link::Unreachable && sim.events()[1].at_us == t0 + 1000 * kMs);
    }

    sim.deliver = nullptr;
    sim.run_for(1000 * kMs);  // the retry at +4 s
    CHECK_EQ(sim.host().link(), Link::Live);
    CHECK_EQ(sim.last(DS5E_MSG_OPENED).at_us, t0 + 4000 * kMs);
}

TEST(session_drops_replayed_and_late_state)
{
    Sim sim;
    sim.start_session();
    sim.host().set_state(pressed(DS5E_BTN_CROSS), sim.now);
    sim.pump();
    const Datagram cross = sim.last(DS5E_MSG_STATE);
    sim.run_for(1 * kMs);

    // A duplicate.
    const uint32_t dropped = sim.board->rx_dropped();
    sim.inject(kHostAt, kBoardAt, cross.bytes);
    CHECK_EQ(sim.board->rx_dropped(), dropped + 1);
    CHECK_EQ(sim.board->last_drop(), ds5e::Drop::StaleSeq);

    // Two STATEs arriving in reverse order: the later one wins.
    sim.deliver = [](const Datagram& d) { return !to_board(d); };
    sim.host().set_state(pressed(DS5E_BTN_SQUARE), sim.now);
    sim.host().set_state(pressed(DS5E_BTN_CIRCLE), sim.now);
    sim.pump();
    const std::vector<Datagram> states = sim.sent(DS5E_MSG_STATE);
    const Datagram square = states[states.size() - 2];
    const Datagram circle = states[states.size() - 1];
    sim.inject(kHostAt, kBoardAt, circle.bytes);
    sim.inject(kHostAt, kBoardAt, square.bytes);
    CHECK_EQ(sim.board->input().buttons, DS5E_BTN_CIRCLE);
    CHECK_EQ(sim.board->last_drop(), ds5e::Drop::StaleSeq);
}

TEST(session_drops_forged_state)
{
    Sim sim;
    sim.start_session();
    const Datagram st = sim.last(DS5E_MSG_STATE);
    const uint32_t accepted = sim.board->input().host_time_us;

    std::vector<uint8_t> forged = st.bytes;
    forged[20] ^= DS5E_BTN_CROSS;  // the buttons
    sim.inject(kHostAt, kBoardAt, forged);
    CHECK_EQ(sim.board->last_drop(), ds5e::Drop::Malformed);
    CHECK_EQ(sim.board->last_wire_error(), ds5e::wire::Result::BadTag);
    CHECK_EQ(sim.board->input().buttons, 0u);

    // The tag covers the header: a replay with a higher seq is no better.
    forged = st.bytes;
    forged[12] = 0x7F;
    sim.inject(kHostAt, kBoardAt, forged);
    CHECK_EQ(sim.board->last_wire_error(), ds5e::wire::Result::BadTag);
    CHECK_EQ(sim.board->input().host_time_us, accepted);
}

TEST(session_wrong_key_never_opens)
{
    Sim sim;
    uint8_t other[DS5E_KEY_SIZE];
    memcpy(other, test_key(), sizeof other);
    other[0] ^= 0x80;
    sim.host().set_key(other);
    sim.host().start(sim.now);
    sim.run_for(1100 * kMs);
    CHECK_EQ(sim.host().link(), Link::Unreachable);
    CHECK(!sim.board->session_active());
    CHECK_EQ(sim.board->last_wire_error(), ds5e::wire::Result::BadTag);
    CHECK_EQ(sim.count(DS5E_MSG_OPEN), 6u);
    CHECK_EQ(sim.count(DS5E_MSG_OPENED), 0u);
}

TEST(session_open_replay_is_dropped)
{
    Sim sim;
    sim.start_session();
    const Datagram open = sim.last(DS5E_MSG_OPEN);
    const uint32_t session = sim.board->session_id();
    sim.run_for(10 * kMs);

    sim.inject(kHostAt, kBoardAt, open.bytes);
    CHECK_EQ(sim.board->last_drop(), ds5e::Drop::StaleNonce);
    sim.inject(kOtherAt, kBoardAt, open.bytes);
    CHECK_EQ(sim.board->last_drop(), ds5e::Drop::StaleNonce);
    CHECK_EQ(sim.board->session_id(), session);
    CHECK(sim.board->session_host() == kHostAt);
    CHECK_EQ(sim.count(DS5E_MSG_OPENED), 1u);
}

TEST(session_board_reboot_is_answered_with_resync)
{
    Sim sim;
    sim.start_session();
    const uint32_t old_session = sim.host().session_id();
    sim.run_for(20 * kMs);
    const size_t events = sim.events().size();

    sim.reboot_board(0xB1);
    sim.run_for(8 * kMs);  // the next heartbeat meets the rebooted board

    const Datagram resync = sim.last(DS5E_MSG_RESYNC);
    CHECK_EQ(resync.session_id(), old_session);
    CHECK(resync.zero_tag());
    CHECK_EQ(sim.host().link(), Link::Live);
    CHECK(sim.host().session_id() != old_session);
    CHECK_EQ(sim.host().session_id(), sim.board->session_id());
    CHECK_EQ(sim.events().size(), events + 4);  // Handshaking, Live, then STATUS and FEEDBACK
    if (sim.events().size() >= events + 2) {
        CHECK(sim.events()[events].link == Link::Handshaking);
        CHECK(sim.events()[events + 1].link == Link::Live);
    }
}

TEST(session_takeover_by_another_host)
{
    Sim sim;
    sim.start_session();
    const uint32_t first = sim.host(0).session_id();
    sim.run_for(10 * kMs);

    Sim::HostNode& b = sim.add_host(kOtherAt, HostSession::Options(), 0xA1);
    b.session->start(sim.now);
    sim.run_for(0);
    CHECK_EQ(sim.host(1).link(), Link::Live);
    CHECK(sim.board->session_host() == kOtherAt);

    // Host 0 learns of it from RESYNC at its next heartbeat; its new OPEN is lost here.
    sim.deliver = [](const Datagram& d) { return !(d.from == kHostAt && d.type() == DS5E_MSG_OPEN); };
    sim.run_for(8 * kMs);
    const Datagram resync = sim.last(DS5E_MSG_RESYNC);
    CHECK(resync.to == kHostAt);
    CHECK_EQ(resync.session_id(), first);
    CHECK_EQ(sim.host(0).link(), Link::Handshaking);
    CHECK_EQ(sim.host(1).link(), Link::Live);
    CHECK(sim.board->session_host() == kOtherAt);
}

TEST(session_close)
{
    Sim sim;
    sim.start_session();
    sim.host().set_state(pressed(DS5E_BTN_CROSS), sim.now);
    sim.run_for(5 * kMs);
    sim.host().stop(sim.now);
    sim.pump();

    const Datagram close = sim.last(DS5E_MSG_CLOSE);
    CHECK_EQ(close.seq(), sim.last(DS5E_MSG_STATE).seq() + 1);
    CHECK(!sim.board->session_active());
    CHECK_EQ(sim.board->input_state(), DS5E_INPUT_NEUTRAL);
    CHECK_EQ(sim.board->input().buttons, 0u);
    CHECK_EQ(sim.host().link(), Link::Idle);
    uint32_t deadline;
    CHECK(!sim.host().poll_timeout(deadline));
    CHECK(!sim.board->poll_timeout(deadline));

    const size_t mark = sim.log.size();
    sim.run_for(2000 * kMs);
    CHECK_EQ(sim.log.size(), mark);
}

TEST(session_stop_during_handshake_sends_nothing)
{
    Sim sim;
    sim.deliver = [](const Datagram&) { return false; };
    sim.host().start(sim.now);
    sim.run_for(50 * kMs);
    sim.host().stop(sim.now);
    sim.run_for(2000 * kMs);
    CHECK_EQ(sim.count(DS5E_MSG_CLOSE), 0u);
    CHECK_EQ(sim.count(DS5E_MSG_HELLO), 1u);
    CHECK_EQ(sim.host().link(), Link::Idle);
}

TEST(session_development_mode)
{
    {  // both ends in development mode, and the host allows it
        Config config;
        config.board_keyed = false;
        config.host_keyed = false;
        config.options.allow_development = true;
        Sim sim(config);
        sim.start_session();
        CHECK_EQ(sim.host().link(), Link::Live);
        CHECK_EQ(sim.last(DS5E_MSG_CHALLENGE).body<ds5e_challenge>().auth_mode, DS5E_AUTH_NONE);
        for (const Datagram& d : sim.log) CHECK(d.zero_tag());
    }
    const struct {
        bool board_keyed, host_keyed, allow;
    } refused[] = {
        {false, false, false},  // the host does not allow development boards
        {false, true, true},    // a keyed host cannot check a development board's zero tags
        {true, false, true},    // a host without a key cannot sign for a keyed board
    };
    for (const auto& r : refused) {
        Config config;
        config.board_keyed = r.board_keyed;
        config.host_keyed = r.host_keyed;
        config.options.allow_development = r.allow;
        Sim sim(config);
        sim.start_session();
        CHECK_EQ(sim.host().link(), Link::Handshaking);
        CHECK_EQ(sim.host().last_drop(), ds5e::Drop::Incompatible);
        CHECK_EQ(sim.count(DS5E_MSG_OPEN), 0u);
    }
}

TEST(session_feedback_on_change_with_min_gap)
{
    Sim sim;
    sim.start_session();
    const uint32_t t0 = sim.now;
    uint8_t report[DS5E_OUTPUT_REPORT_SIZE];
    for (size_t i = 0; i < sizeof report; ++i) report[i] = static_cast<uint8_t>(i + 1);
    report[0] = 0x02;

    sim.run_for(3 * kMs);
    sim.board->set_output_report(report, sizeof report, sim.now);
    sim.run_for(6 * kMs + 999);
    CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 1u);  // 10 ms after the first one at most
    sim.run_for(1);
    CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 2u);
    ds5e_feedback f = sim.last(DS5E_MSG_FEEDBACK).body<ds5e_feedback>();
    CHECK_EQ(sim.last(DS5E_MSG_FEEDBACK).at_us, t0 + 10 * kMs);
    CHECK_EQ(f.output_count, 1u);
    CHECK_EQ(f.report_length, DS5E_OUTPUT_REPORT_SIZE);
    CHECK_BYTES(f.output_report, report, sizeof report);
    const Event& e = sim.events().back();
    CHECK(e.kind == Event::Kind::Feedback);
    CHECK_BYTES(e.feedback.output_report, report, sizeof report);

    // The same report again only counts; the next FEEDBACK is the refresh.
    sim.run_for(10 * kMs);
    sim.board->set_output_report(report, sizeof report, sim.now);
    sim.run_for(10 * kMs);  // +30 ms
    CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 2u);
    sim.board->set_haptics(10, 20, sim.now);
    sim.run_for(0);
    CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 3u);
    f = sim.last(DS5E_MSG_FEEDBACK).body<ds5e_feedback>();
    CHECK_EQ(sim.last(DS5E_MSG_FEEDBACK).at_us, t0 + 30 * kMs);
    CHECK_EQ(f.output_count, 2u);
    CHECK(f.haptic_left == 10 && f.haptic_right == 20);
    sim.run_for(1000 * kMs);
    CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 4u);
    CHECK_EQ(sim.last(DS5E_MSG_FEEDBACK).at_us, t0 + 1030 * kMs);
}

TEST(session_feedback_follows_subscriptions)
{
    uint8_t report[DS5E_OUTPUT_REPORT_SIZE] = {0x02, 0xFF};
    {
        Config config;
        config.options.subscribe = DS5E_SUB_STATUS | DS5E_SUB_FEEDBACK_HAPTICS;
        Sim sim(config);
        sim.start_session();
        CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 1u);
        sim.board->set_output_report(report, sizeof report, sim.now);
        sim.run_for(100 * kMs);
        CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 1u);  // not subscribed: no FEEDBACK for it
        sim.board->set_haptics(1, 2, sim.now);
        sim.run_for(0);
        CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 2u);
        const ds5e_feedback f = sim.last(DS5E_MSG_FEEDBACK).body<ds5e_feedback>();
        CHECK_EQ(f.report_length, 0u);
        const uint8_t zeros[DS5E_OUTPUT_REPORT_SIZE] = {};
        CHECK_BYTES(f.output_report, zeros, sizeof zeros);
        CHECK(f.haptic_left == 1 && f.haptic_right == 2);
    }
    {
        Config config;
        config.options.subscribe = DS5E_SUB_STATUS;
        Sim sim(config);
        sim.start_session();
        sim.board->set_output_report(report, sizeof report, sim.now);
        sim.board->set_haptics(1, 2, sim.now);
        sim.run_for(2000 * kMs);
        CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 0u);
    }
    {
        Config config;
        config.options.subscribe = 0xF0;  // unknown bits only
        Sim sim(config);
        sim.start_session();
        CHECK_EQ(sim.last(DS5E_MSG_OPEN).body<ds5e_open>().subscribe, DS5E_SUB_STATUS);  // STATUS is forced
        CHECK_EQ(sim.host().granted().subscribe, DS5E_SUB_STATUS);
    }
}

TEST(session_feedback_carries_what_the_console_has_set)
{
    Sim sim;
    ds5e::BoardHealth health;
    health.usb_state = DS5E_USB_CONFIGURED;
    sim.board->set_health(health, sim.now);

    // Set before the session opened: its first FEEDBACK has it.
    uint8_t light[DS5E_OUTPUT_REPORT_SIZE] = {0x02};
    light[2] = 0x04 | 0x10;  // lightbar, player LEDs
    light[44] = 0x04;
    light[45] = 0x11;
    light[46] = 0x22;
    light[47] = 0x33;
    sim.board->set_output_report(light, sizeof light, sim.now);
    sim.start_session();
    const uint32_t t0 = sim.now;
    CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 1u);
    ds5e_feedback f = sim.last(DS5E_MSG_FEEDBACK).body<ds5e_feedback>();
    CHECK_EQ(f.report_length, DS5E_OUTPUT_REPORT_SIZE);
    CHECK_BYTES(f.output_report, light, sizeof light);

    // Two reports inside the 10 ms gap, each naming one part: the next FEEDBACK has all three parts.
    uint8_t rumble[DS5E_OUTPUT_REPORT_SIZE] = {0x02};
    rumble[1] = 0x01 | 0x02;  // compatible vibration, haptics select
    rumble[3] = 0x40;
    rumble[4] = 0xC0;
    sim.board->set_output_report(rumble, sizeof rumble, sim.now);
    sim.run_for(2 * kMs);
    uint8_t trigger[DS5E_OUTPUT_REPORT_SIZE] = {0x02};
    trigger[1] = 0x04;  // right trigger effect
    trigger[11] = 0x21;
    sim.board->set_output_report(trigger, sizeof trigger, sim.now);
    sim.run_for(8 * kMs);
    CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 2u);
    CHECK_EQ(sim.last(DS5E_MSG_FEEDBACK).at_us, t0 + 10 * kMs);
    f = sim.last(DS5E_MSG_FEEDBACK).body<ds5e_feedback>();
    CHECK_EQ(f.output_count, 3u);
    CHECK_EQ(f.output_report[1], 0x07u);
    CHECK_EQ(f.output_report[2], 0x14u);
    CHECK(f.output_report[3] == 0x40 && f.output_report[4] == 0xC0 && f.output_report[11] == 0x21);
    CHECK(f.output_report[44] == 0x04 && f.output_report[45] == 0x11 && f.output_report[47] == 0x33);

    // Suspend and resume keep it.
    health.usb_state = DS5E_USB_SUSPENDED;
    sim.board->set_health(health, sim.now);
    health.usb_state = DS5E_USB_CONFIGURED;
    sim.board->set_health(health, sim.now);
    sim.run_for(20 * kMs);
    CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 2u);

    // A USB reset: the state is gone, and FEEDBACK says so at once.
    health.usb_state = DS5E_USB_ATTACHED;
    sim.board->set_health(health, sim.now);
    sim.run_for(0);
    CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 3u);
    f = sim.last(DS5E_MSG_FEEDBACK).body<ds5e_feedback>();
    CHECK_EQ(f.report_length, 0u);
    const uint8_t zeros[DS5E_OUTPUT_REPORT_SIZE] = {};
    CHECK_BYTES(f.output_report, zeros, sizeof zeros);
    CHECK_EQ(f.output_count, 3u);

    // After it, only what the console sends anew.
    health.usb_state = DS5E_USB_CONFIGURED;
    sim.board->set_health(health, sim.now);
    sim.run_for(20 * kMs);
    sim.board->set_output_report(rumble, sizeof rumble, sim.now);
    sim.run_for(0);
    CHECK_EQ(sim.count(DS5E_MSG_FEEDBACK), 4u);
    f = sim.last(DS5E_MSG_FEEDBACK).body<ds5e_feedback>();
    CHECK_BYTES(f.output_report, rumble, sizeof rumble);
}

TEST(session_status_reports_latency_and_health)
{
    Sim sim;
    sim.start_session();
    sim.run_for(5 * kMs);
    const uint32_t sent_at = sim.now;
    sim.host().set_state(pressed(DS5E_BTN_CROSS), sim.now);
    sim.pump();

    ds5e::BoardHealth health;
    health.usb_state = DS5E_USB_ATTACHED;
    sim.board->set_health(health, sim.now);
    sim.run_for(0);
    ds5e_status st = sim.last(DS5E_MSG_STATUS).body<ds5e_status>();
    CHECK_EQ(sim.last(DS5E_MSG_STATUS).at_us, sim.now);  // a health change is reported at once
    CHECK_EQ(st.usb_state, DS5E_USB_ATTACHED);
    CHECK_EQ(st.rx_to_usb_us, DS5E_RX_TO_USB_PENDING);
    CHECK_EQ(st.state_seq, 2u);
    CHECK_EQ(st.state_host_time_us, sent_at);

    sim.run_for(1500);
    sim.board->note_state_sent(sim.now);
    sim.run_for(500);
    sim.board->note_state_sent(sim.now);  // only the first report that carried the STATE counts
    health.usb_state = DS5E_USB_CONFIGURED;
    health.pad_state = DS5E_PAD_READY;
    health.poll_interval_us = 4000;
    health.ctl_forwarded = 12;
    sim.board->set_health(health, sim.now);
    sim.run_for(0);
    st = sim.last(DS5E_MSG_STATUS).body<ds5e_status>();
    CHECK_EQ(st.rx_to_usb_us, 1500u);
    CHECK_EQ(st.usb_state, DS5E_USB_CONFIGURED);
    CHECK_EQ(st.pad_state, DS5E_PAD_READY);
    CHECK_EQ(st.poll_interval_us, 4000u);
    CHECK_EQ(st.ctl_forwarded, 12u);
    CHECK_EQ(st.rx_accepted, 2u);
    CHECK_EQ(st.board_time_us, sim.now);

    // Unchanged health does not send STATUS early.
    const size_t status = sim.count(DS5E_MSG_STATUS);
    health.ctl_forwarded = 13;
    sim.board->set_health(health, sim.now);
    sim.run_for(0);
    CHECK_EQ(sim.count(DS5E_MSG_STATUS), status);
}

TEST(session_hat_is_clamped)
{
    Sim sim;
    sim.start_session();
    ds5e_state s = neutral_state();
    s.hat = 12;
    sim.host().set_state(s, sim.now);
    sim.pump();
    CHECK_EQ(sim.board->input().hat, DS5E_HAT_RELEASED);
}

namespace {

// Drives both ends through handshake, input, loss, failsafe, link timeout, feedback and close.
template <typename Advance>
void long_scenario(Sim& sim, Advance advance)
{
    sim.host().start(sim.now);
    advance(sim, 30 * kMs);
    sim.host().set_state(pressed(DS5E_BTN_CROSS), sim.now);
    advance(sim, 75 * kMs);
    const uint8_t report[DS5E_OUTPUT_REPORT_SIZE] = {0x02, 0x10, 0x20};
    sim.board->set_output_report(report, sizeof report, sim.now);
    advance(sim, 40 * kMs);
    sim.deliver = [](const Datagram& d) { return !to_board(d); };
    advance(sim, 180 * kMs);
    sim.deliver = nullptr;
    advance(sim, 100 * kMs);
    sim.deliver = [](const Datagram& d) { return !to_host(d); };
    advance(sim, 650 * kMs);
    sim.deliver = nullptr;
    advance(sim, 400 * kMs);
    sim.board->set_haptics(5, 6, sim.now);
    sim.host().set_state(pressed(DS5E_BTN_TRIANGLE), sim.now);
    advance(sim, 1200 * kMs);
    sim.host().stop(sim.now);
    advance(sim, 100 * kMs);
}

bool same_log(const Sim& a, const Sim& b)
{
    if (a.log.size() != b.log.size()) return false;
    for (size_t i = 0; i < a.log.size(); ++i) {
        const Datagram& x = a.log[i];
        const Datagram& y = b.log[i];
        if (x.at_us != y.at_us || x.from != y.from || x.to != y.to || x.bytes != y.bytes) return false;
    }
    return true;
}

}  // namespace

TEST(session_deadlines_match_fixed_ticks)
{
    // poll_timeout() names every deadline exactly: jumping between deadlines gives the same
    // traffic, to the microsecond and the byte, as calling handle_timeout() every millisecond.
    Sim by_deadline;
    long_scenario(by_deadline, [](Sim& s, uint32_t us) { s.run_for(us); });
    Sim by_tick;
    long_scenario(by_tick, [](Sim& s, uint32_t us) { s.tick_for(us, kMs); });
    CHECK_EQ(by_deadline.log.size(), by_tick.log.size());
    CHECK(same_log(by_deadline, by_tick));

    // The scenario went through every timer: failsafe, link timeout (a second handshake), the
    // FEEDBACK gap and refresh, and CLOSE.
    bool failsafe = false;
    for (const Datagram& d : by_deadline.sent(DS5E_MSG_STATUS))
        failsafe |= d.body<ds5e_status>().input_state == DS5E_INPUT_FAILSAFE;
    CHECK(failsafe);
    CHECK_EQ(by_deadline.count(DS5E_MSG_OPENED), 2u);
    CHECK(by_deadline.count(DS5E_MSG_FEEDBACK) >= 4);
    CHECK_EQ(by_deadline.count(DS5E_MSG_CLOSE), 1u);
}

TEST(session_is_deterministic)
{
    Sim a;
    long_scenario(a, [](Sim& s, uint32_t us) { s.run_for(us); });
    Sim b;
    long_scenario(b, [](Sim& s, uint32_t us) { s.run_for(us); });
    CHECK(same_log(a, b));

    Config other;
    other.board_seed = 0xC0;
    Sim c(other);
    c.start_session();
    CHECK(c.board->session_id() != b.sent(DS5E_MSG_OPENED)[0].session_id());
    CHECK(c.last(DS5E_MSG_CHALLENGE).body<ds5e_challenge>().board_nonce
          != b.sent(DS5E_MSG_CHALLENGE)[0].body<ds5e_challenge>().board_nonce);
}

TEST(session_survives_clock_wrap)
{
    {
        Config config;
        config.start_us = 0u - 150 * kMs;  // the 32-bit clock wraps 150 ms in
        Sim sim(config);
        sim.start_session();
        sim.run_for(1000 * kMs);
        CHECK_EQ(sim.host().link(), Link::Live);
        CHECK_EQ(sim.count(DS5E_MSG_HELLO), 1u);
        CHECK_EQ(sim.count(DS5E_MSG_STATE), 126u);
        CHECK_EQ(sim.count(DS5E_MSG_STATUS), 21u);
        CHECK_EQ(sim.board->input_state(), DS5E_INPUT_LIVE);
    }
    {
        Config config;
        config.start_us = 0u - 50 * kMs;
        Sim sim(config);
        sim.start_session();
        sim.deliver = [](const Datagram& d) { return !to_board(d); };
        sim.run_for(99 * kMs);
        CHECK_EQ(sim.board->input_state(), DS5E_INPUT_LIVE);
        sim.run_for(1 * kMs);
        CHECK_EQ(sim.board->input_state(), DS5E_INPUT_FAILSAFE);
        CHECK_EQ(sim.now, 50 * kMs);
    }
}
