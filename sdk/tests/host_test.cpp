// Host and VirtualBoard over real UDP on the loopback. MIT License.
//
// Timing bounds here are loose on purpose: a loaded machine delays a thread by tens of
// milliseconds. What each test proves is structural (a session opens, a state arrives); the
// cadence checks only tell a loop that waits from one that polls or ticks at 15.6 ms.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "ds5e/clock.hpp"
#include "ds5e/discover.hpp"
#include "ds5e/host.hpp"
#include "ds5e/virtual_board.hpp"
#include "test.hpp"

using namespace ds5e;
using Link = HostSession::Link;

namespace {

const uint8_t* key()
{
    static uint8_t k[DS5E_KEY_SIZE];
    for (size_t i = 0; i < sizeof k; ++i) k[i] = static_cast<uint8_t>(0xA0 + i);
    return k;
}

template <typename Predicate>
bool eventually(Predicate predicate, int timeout_ms = 3000)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < end) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return predicate();
}

struct EventLog {
    std::mutex               mutex;
    std::vector<Host::Event> events;

    void add(const Host::Event& e)
    {
        std::lock_guard<std::mutex> lock(mutex);
        events.push_back(e);
    }
    size_t count(Host::BoardId board, HostSession::Event::Kind kind)
    {
        std::lock_guard<std::mutex> lock(mutex);
        size_t n = 0;
        for (const Host::Event& e : events) n += e.board == board && e.event.kind == kind;
        return n;
    }
    size_t links(Host::BoardId board, Link link)
    {
        std::lock_guard<std::mutex> lock(mutex);
        size_t n = 0;
        for (const Host::Event& e : events)
            n += e.board == board && e.event.kind == HostSession::Event::Kind::Link && e.event.link == link;
        return n;
    }
    bool feedback_with(Host::BoardId board, const uint8_t* report, size_t length)
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const Host::Event& e : events) {
            if (e.board == board && e.event.kind == HostSession::Event::Kind::Feedback
                && e.event.feedback.report_length == length
                && std::memcmp(e.event.feedback.output_report, report, length) == 0)
                return true;
        }
        return false;
    }
};

VirtualBoard::Options board_options(uint64_t id = 0x00C0FFEE, bool development = false)
{
    VirtualBoard::Options o;
    o.bind = Endpoint{kLoopback, 0};
    o.identity.board_id = id;
    o.identity.firmware_version = 0x000100;
    std::memcpy(o.identity.label, "virtual", 7);
    std::memcpy(o.key, key(), DS5E_KEY_SIZE);
    o.development = development;
    return o;
}

Host::Options host_options(EventLog& log)
{
    Host::Options o;
    o.bind = Endpoint{kLoopback, 0};
    o.on_event = [&log](const Host::Event& e) { log.add(e); };
    return o;
}

Host::BoardConfig config_for(const VirtualBoard& board, bool development = false)
{
    Host::BoardConfig c;
    c.address = board.local_endpoint();
    std::memcpy(c.key, key(), DS5E_KEY_SIZE);
    c.development = development;
    return c;
}

ds5e_state pressed(uint32_t buttons)
{
    ds5e_state s;
    ds5e_state_set_neutral(&s);
    s.buttons = buttons;
    return s;
}

}  // namespace

TEST(host_opens_a_session_with_a_virtual_board)
{
    VirtualBoard board(board_options());
    EventLog log;
    Host host(host_options(log));
    const Host::BoardId id = host.add_board(config_for(board));
    CHECK(id != 0);
    CHECK(eventually([&] { return host.link(id) == Link::Live; }));
    CHECK(eventually([&] { return board.input_state() == DS5E_INPUT_LIVE; }));
    CHECK(board.session_id() != 0);
    CHECK(eventually([&] { return log.count(id, HostSession::Event::Kind::Status) >= 1; }));
    CHECK_EQ(log.links(id, Link::Handshaking), 1u);
    CHECK_EQ(log.links(id, Link::Live), 1u);

    CHECK(host.set_state(id, pressed(DS5E_BTN_CROSS)));
    CHECK(eventually([&] { return board.input().buttons == DS5E_BTN_CROSS; }));
    CHECK(!host.set_state(id + 1, pressed(DS5E_BTN_CROSS)));  // no such board
    CHECK_EQ(host.add_board(config_for(board)), 0u);          // one session per address
}

TEST(host_heartbeat_keeps_the_board_live_without_polling)
{
    VirtualBoard board(board_options());
    EventLog log;
    Host host(host_options(log));
    const Host::BoardId id = host.add_board(config_for(board));
    CHECK(eventually([&] { return host.link(id) == Link::Live; }));
    CHECK(host.set_state(id, pressed(DS5E_BTN_SQUARE)));

    const VirtualBoard::Stats board_before = board.stats();
    const Host::Stats host_before = host.stats();
    const uint64_t begin = monotonic_us();
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    const uint64_t elapsed_ms = (monotonic_us() - begin) / 1000;
    const uint64_t states = board.stats().states - board_before.states;
    const Host::Stats host_after = host.stats();
    const uint64_t passes = (host_after.passes_deadline + host_after.passes_datagram + host_after.passes_wake)
                            - (host_before.passes_deadline + host_before.passes_datagram + host_before.passes_wake);

    // One STATE every 8 ms: 100 in 800 ms. A loop on the default 15.6 ms tick sends about 51, one
    // whose timer never fires about 22. A shared CI runner is held to the second only.
    std::printf("  %llu states and %llu passes in %llu ms\n", static_cast<unsigned long long>(states),
                static_cast<unsigned long long>(passes), static_cast<unsigned long long>(elapsed_ms));
    CHECK(states * 8 >= elapsed_ms * (test::on_ci() ? 2u : 3u) / 4);
    CHECK(states * 8 <= elapsed_ms * 3 / 2 + 40);
    // About one pass a heartbeat and one a STATUS: a polling loop would make hundreds more.
    CHECK(passes < elapsed_ms / 3);
    CHECK_EQ(board.input_state(), DS5E_INPUT_LIVE);
    CHECK_EQ(board.input().buttons, DS5E_BTN_SQUARE);
}

TEST(host_receives_feedback)
{
    VirtualBoard board(board_options());
    EventLog log;
    Host host(host_options(log));
    const Host::BoardId id = host.add_board(config_for(board));
    CHECK(eventually([&] { return host.link(id) == Link::Live; }));
    uint8_t report[DS5E_OUTPUT_REPORT_SIZE] = {0x02, 0xFF, 0x57};
    report[44] = 0x10;  // somewhere in the lightbar's bytes
    board.set_output_report(report, sizeof report);
    CHECK(eventually([&] { return log.feedback_with(id, report, sizeof report); }));
}

TEST(host_reopens_after_the_board_reboots)
{
    VirtualBoard board(board_options());
    EventLog log;
    Host host(host_options(log));
    const Host::BoardId id = host.add_board(config_for(board));
    CHECK(eventually([&] { return host.link(id) == Link::Live && board.session_id() != 0; }));
    const uint32_t first = board.session_id();
    board.reboot();
    CHECK(eventually([&] { return board.session_id() != 0 && board.session_id() != first; }));
    CHECK(eventually([&] { return host.link(id) == Link::Live; }));
    CHECK_EQ(log.links(id, Link::Handshaking), 2u);  // the first handshake, and the one RESYNC began
    CHECK(host.set_state(id, pressed(DS5E_BTN_TRIANGLE)));
    CHECK(eventually([&] { return board.input().buttons == DS5E_BTN_TRIANGLE; }));
}

TEST(host_development_mode)
{
    VirtualBoard board(board_options(1, true));
    EventLog log;
    Host host(host_options(log));
    const Host::BoardId id = host.add_board(config_for(board, true));
    CHECK(eventually([&] { return host.link(id) == Link::Live; }));

    // A keyed host refuses the development board.
    EventLog other_log;
    Host keyed(host_options(other_log));
    const Host::BoardId other = keyed.add_board(config_for(board, false));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(keyed.link(other) == Link::Handshaking);
}

TEST(host_with_the_wrong_key_never_opens)
{
    VirtualBoard board(board_options());
    EventLog log;
    Host host(host_options(log));
    Host::BoardConfig c = config_for(board);
    c.key[0] ^= 1;
    const Host::BoardId id = host.add_board(c);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(host.link(id) == Link::Handshaking);
    CHECK_EQ(board.session_id(), 0u);
}

TEST(host_remove_board_closes_the_session)
{
    VirtualBoard board(board_options());
    EventLog log;
    Host host(host_options(log));
    const Host::BoardId id = host.add_board(config_for(board));
    CHECK(eventually([&] { return board.session_id() != 0; }));
    CHECK(host.remove_board(id));
    CHECK(!host.remove_board(id));
    CHECK(host.link(id) == Link::Idle);
    CHECK(eventually([&] { return board.session_id() == 0; }));
}

TEST(host_drives_two_boards)
{
    VirtualBoard a(board_options(1));
    VirtualBoard b(board_options(2));
    EventLog log;
    Host host(host_options(log));
    const Host::BoardId ia = host.add_board(config_for(a));
    const Host::BoardId ib = host.add_board(config_for(b));
    CHECK(eventually([&] { return host.link(ia) == Link::Live && host.link(ib) == Link::Live; }));
    CHECK(host.set_state(ia, pressed(DS5E_BTN_L1)));
    CHECK(host.set_state(ib, pressed(DS5E_BTN_R1)));
    CHECK(eventually([&] { return a.input().buttons == DS5E_BTN_L1 && b.input().buttons == DS5E_BTN_R1; }));
    CHECK_EQ(host.stats().unknown_source, 0u);
}

TEST(host_destructor_closes_live_sessions)
{
    VirtualBoard board(board_options());
    {
        EventLog log;
        Host host(host_options(log));
        const Host::BoardId id = host.add_board(config_for(board));
        CHECK(eventually([&] { return board.session_id() != 0; }));
        (void)id;
    }
    CHECK(eventually([&] { return board.session_id() == 0; }));
}

TEST(virtual_board_reports_input_at_the_console_read)
{
    std::mutex mutex;
    std::vector<uint32_t> seen;
    VirtualBoard::Options o = board_options();
    o.on_input = [&](const ds5e_state& input, uint8_t) {
        std::lock_guard<std::mutex> lock(mutex);
        seen.push_back(input.buttons);
    };
    VirtualBoard board(o);
    EventLog log;
    Host host(host_options(log));
    const Host::BoardId id = host.add_board(config_for(board));
    CHECK(eventually([&] { return host.link(id) == Link::Live; }));
    host.set_state(id, pressed(DS5E_BTN_CIRCLE));
    CHECK(eventually([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return !seen.empty() && seen.back() == DS5E_BTN_CIRCLE;
    }));
    // Heartbeats repeat the same input: no new report of it.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::lock_guard<std::mutex> lock(mutex);
    size_t circles = 0;
    for (uint32_t b : seen) circles += b == DS5E_BTN_CIRCLE;
    CHECK_EQ(circles, 1u);
}

TEST(discover_finds_a_virtual_board)
{
    VirtualBoard board(board_options(0x1234ABCD));
    const std::vector<Discovery::Found> found = discover(board.local_endpoint(), 300);
    CHECK_EQ(found.size(), 1u);
    if (found.empty()) return;
    CHECK(found[0].from == board.local_endpoint());
    CHECK_EQ(found[0].challenge.board_id, 0x1234ABCDull);
    CHECK_EQ(found[0].challenge.auth_mode, DS5E_AUTH_HMAC_SHA256);
    CHECK_EQ(found[0].challenge.flags, DS5E_BOARD_CONSOLE_CONNECTED | DS5E_BOARD_PAD_READY);
    CHECK(std::strncmp(found[0].challenge.label, "virtual", DS5E_LABEL_SIZE) == 0);
}
