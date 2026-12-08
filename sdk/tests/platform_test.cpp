// The SDK's platform layer: clock, timer resolution, randomness, endpoints, socket, wait. MIT License.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include "ds5e/clock.hpp"
#include "ds5e/net.hpp"
#include "ds5e/random.hpp"
#include "test.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

using namespace ds5e;

namespace {

uint64_t median(std::vector<uint64_t> v)
{
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

}  // namespace

TEST(clock_counts_microseconds)
{
    const auto steady_begin = std::chrono::steady_clock::now();
    const uint64_t begin = monotonic_us();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const uint64_t ours = monotonic_us() - begin;
    const auto steady = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()
                                                                              - steady_begin)
                            .count();
    CHECK(ours >= 30000);
    CHECK(ours < 1000000);
    const long long difference = static_cast<long long>(ours) - static_cast<long long>(steady);
    const long long tolerance = test::on_ci() ? 20000 : 2000;
    CHECK(difference > -tolerance && difference < tolerance);

    uint64_t previous = monotonic_us();
    for (int i = 0; i < 100000; ++i) {
        const uint64_t now = monotonic_us();
        CHECK(now >= previous);
        if (now < previous) break;
        previous = now;
    }
}

TEST(clock_maps_session_deadlines)
{
    const uint64_t now = 0x100000000ull + 1000;  // the session clock wrapped to 1000
    CHECK_EQ(monotonic_deadline(9000, now), now + 8000);
    CHECK_EQ(monotonic_deadline(1000, now), now);
    CHECK_EQ(monotonic_deadline(500, now), now);  // already due
    CHECK_EQ(monotonic_deadline(0xFFFFFF00u, now), now);  // due before the wrap
    CHECK_EQ(monotonic_deadline(0x0000F000u, 0xFFFFF000ull), 0xFFFFF000ull + 0x10000);  // across it
}

#ifdef _WIN32

namespace {

constexpr uint32_t kTimer = detail::kThrottleIgnoreTimerResolution;
constexpr uint32_t kEco = detail::kThrottleExecutionSpeed;

bool throttling_here()
{
    uint32_t c;
    uint32_t s;
    return detail::set_power_throttling(kTimer, 0) && detail::power_throttling(c, s);
}

bool reads(uint32_t control, uint32_t state)
{
    uint32_t c = 0;
    uint32_t s = 0;
    return detail::power_throttling(c, s) && c == control && s == state;
}

}  // namespace

TEST(timer_resolution_opts_out_and_keeps_the_process_choice)
{
    if (!throttling_here()) {
        std::printf("  (no timer-resolution throttling on this system)\n");
        return;
    }
    CHECK(detail::set_power_throttling(kEco, 0));  // efficiency mode chosen off, as an application might
    {
        TimerResolution raised;
        CHECK(raised.raised());
        CHECK(reads(kEco | kTimer, 0));
    }
    CHECK(detail::set_power_throttling(0, 0));
}

TEST(timer_resolution_last_release_puts_back_what_the_first_found)
{
    if (!throttling_here()) return;
    const uint32_t found[][2] = {{kEco | kTimer, kTimer}, {kEco, 0}};
    for (const auto& f : found) {
        CHECK(detail::set_power_throttling(f[0], f[1]));
        auto first = std::make_unique<TimerResolution>();
        auto second = std::make_unique<TimerResolution>();
        CHECK(reads(kEco | kTimer, 0));
        first.reset();
        CHECK(reads(kEco | kTimer, 0));  // one holder left
        second.reset();
        CHECK(reads(f[0], f[1]));
    }
    CHECK(detail::set_power_throttling(0, 0));
}

TEST(timer_resolution_last_release_keeps_what_the_application_chose_meanwhile)
{
    if (!throttling_here()) return;
    CHECK(detail::set_power_throttling(0, 0));
    {
        TimerResolution raised;
        CHECK(reads(kTimer, 0));
        CHECK(detail::set_power_throttling(kEco | kTimer, 0));  // read, its own added
    }
    CHECK(reads(kEco, 0));  // the timer's bits as found, its own choice kept
    {
        TimerResolution raised;
        CHECK(detail::set_power_throttling(kTimer, kTimer));  // it asked for the throttling itself
    }
    CHECK(reads(kTimer, kTimer));  // left as it chose
    CHECK(detail::set_power_throttling(0, 0));
}

TEST(timer_resolution_makes_1ms_waits_short)
{
    TimerResolution raised;
    HANDLE never = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::vector<uint64_t> lasted;
    for (int i = 0; i < 20; ++i) {
        const uint64_t begin = monotonic_us();
        WaitForSingleObject(never, 1);
        lasted.push_back(monotonic_us() - begin);
    }
    CloseHandle(never);
    CHECK(median(lasted) < (test::on_ci() ? 8000u : 4000u));  // 2 ms raised, 16 ms at the default tick
}

#endif

TEST(random_bytes_vary)
{
    uint8_t a[32] = {};
    uint8_t b[32] = {};
    random_bytes(a, sizeof a);
    random_bytes(b, sizeof b);
    CHECK(std::memcmp(a, b, sizeof a) != 0);
    int zeros = 0;
    for (uint8_t x : a) zeros += x == 0;
    CHECK(zeros < 8);
}

TEST(endpoint_text)
{
    auto e = parse_endpoint("192.168.1.50");
    CHECK(e && e->ip == 0xC0A80132u && e->port == DS5E_DEFAULT_PORT);
    e = parse_endpoint("10.0.0.1:1234");
    CHECK(e && e->ip == 0x0A000001u && e->port == 1234);
    e = parse_endpoint("255.255.255.255:65535", 7);
    CHECK(e && e->ip == 0xFFFFFFFFu && e->port == 65535);
    CHECK(!parse_endpoint(""));
    CHECK(!parse_endpoint("1.2.3"));
    CHECK(!parse_endpoint("1.2.3.4.5"));
    CHECK(!parse_endpoint("1.2.3.256"));
    CHECK(!parse_endpoint("1.2.3.4:"));
    CHECK(!parse_endpoint("1.2.3.4:65536"));
    CHECK(!parse_endpoint("1.2.3.4:12x"));
    CHECK(!parse_endpoint("a.b.c.d"));
    CHECK(to_string(Endpoint{0xC0A80132u, 9555}) == "192.168.1.50:9555");
}

TEST(udp_round_trip_on_loopback)
{
    UdpSocket a(Endpoint{kLoopback, 0});
    UdpSocket b(Endpoint{kLoopback, 0});
    const Endpoint at_b = b.local_endpoint();
    CHECK_EQ(at_b.ip, kLoopback);
    CHECK(at_b.port != 0);

    uint8_t buffer[64];
    Endpoint from;
    size_t size = 0;
    CHECK(b.receive_from(from, buffer, sizeof buffer, size) == UdpSocket::Receive::Nothing);
    CHECK(a.send_to(at_b, "hello", 5));
    Waiter waiter(b);
    CHECK(waiter.wait(monotonic_us() + 1000000) == Waiter::Result::Readable);
    CHECK(b.receive_from(from, buffer, sizeof buffer, size) == UdpSocket::Receive::Datagram);
    CHECK_EQ(size, 5u);
    CHECK(std::memcmp(buffer, "hello", 5) == 0);
    CHECK(from == a.local_endpoint());
    CHECK(b.receive_from(from, buffer, sizeof buffer, size) == UdpSocket::Receive::Nothing);

    // A datagram to a port nobody holds does not fail the next receive (Windows reports it).
    UdpSocket gone(Endpoint{kLoopback, 0});
    const Endpoint nobody = gone.local_endpoint();
    gone = UdpSocket();
    CHECK(b.send_to(nobody, "x", 1));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(a.send_to(at_b, "again", 5));
    CHECK(waiter.wait(monotonic_us() + 1000000) == Waiter::Result::Readable);
    UdpSocket::Receive r;
    do {
        r = b.receive_from(from, buffer, sizeof buffer, size);
    } while (r == UdpSocket::Receive::Failed);
    CHECK(r == UdpSocket::Receive::Datagram);
    CHECK_EQ(size, 5u);
}

TEST(waiter_never_ends_before_its_deadline)
{
    TimerResolution raised;
    UdpSocket s(Endpoint{kLoopback, 0});
    Waiter waiter(s);
    std::vector<uint64_t> late;
    for (int i = 0; i < 20; ++i) {
        const uint64_t deadline = monotonic_us() + 3000 + static_cast<uint64_t>(i * 137 % 1000);
        CHECK(waiter.wait(deadline) == Waiter::Result::Deadline);
        const uint64_t now = monotonic_us();
        CHECK(now >= deadline);
        late.push_back(now - deadline);
    }
    // Within a millisecond or two, whatever the system tick.
    CHECK(median(late) < (test::on_ci() ? 8000u : 3000u));
}

TEST(waiter_wakes_from_another_thread)
{
    UdpSocket s(Endpoint{kLoopback, 0});
    Waiter waiter(s);
    std::thread other([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        waiter.wake();
    });
    const uint64_t begin = monotonic_us();
    CHECK(waiter.wait(monotonic_us() + 10000000) == Waiter::Result::Woken);
    CHECK(monotonic_us() - begin < 5000000);
    other.join();

    // A wake with nobody waiting ends the next wait at once, and only that one.
    waiter.wake();
    CHECK(waiter.wait(monotonic_us() + 10000000) == Waiter::Result::Woken);
    CHECK(waiter.wait(monotonic_us() + 2000) == Waiter::Result::Deadline);
}
