// A board in software. MIT License.
#include "ds5e/virtual_board.hpp"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <optional>
#include <thread>

#include "ds5e/clock.hpp"
#include "ds5e/nonce.hpp"
#include "ds5e/random.hpp"
#include "io_thread.hpp"

namespace ds5e {
namespace {

constexpr uint32_t kConsolePollUs = 4000;  // a PS5 reads the controller every 4 ms

bool same_input(const ds5e_state& a, const ds5e_state& b)
{
    return memcmp(reinterpret_cast<const uint8_t*>(&a) + sizeof a.host_time_us,
                  reinterpret_cast<const uint8_t*>(&b) + sizeof b.host_time_us,
                  sizeof a - sizeof a.host_time_us) == 0;
}

}  // namespace

struct VirtualBoard::Impl {
    explicit Impl(const Options& o) : options(o), socket(o.bind), waiter(socket)
    {
        if (options.raise_timer_resolution) resolution.emplace();
        power_on(monotonic_us());
        thread = std::thread([this] { run(); });
    }

    ~Impl()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        waiter.wake();
        if (thread.joinable()) thread.join();
    }

    // Under the lock (or before the thread starts).
    void power_on(uint64_t now)
    {
        uint8_t seed[NonceSource::kSeedSize];
        random_bytes(seed, sizeof seed);
        session = std::make_unique<BoardSession>(options.identity, seed);
        if (options.development)
            session->set_development_mode();
        else
            session->set_key(options.key);
        BoardHealth health;
        health.usb_state = DS5E_USB_CONFIGURED;
        health.pad_state = DS5E_PAD_READY;
        health.poll_interval_us = kConsolePollUs;
        session->set_health(health, session_clock(now));
        ds5e_state_set_neutral(&console_input);
        console_input_state = DS5E_INPUT_NEUTRAL;
        next_console_read = now + kConsolePollUs;
    }

    void flush()
    {
        Transmit t;
        while (session->poll_transmit(t)) {
            if (socket.send_to(t.to, t.data, t.length)) ++stats.sent;
        }
    }

    void receive(uint32_t now)
    {
        uint8_t buffer[2048];
        for (int i = 0; i < 256; ++i) {
            Endpoint from;
            size_t size = 0;
            const UdpSocket::Receive r = socket.receive_from(from, buffer, sizeof buffer, size);
            if (r == UdpSocket::Receive::Nothing) return;
            if (r == UdpSocket::Receive::Failed) continue;
            ++stats.received;
            if (size > 5 && buffer[5] == DS5E_MSG_STATE) ++stats.states;
            session->handle_datagram(from, buffer, size, now);
        }
    }

    void run()
    {
        detail::name_io_thread("ds5e board");
        for (;;) {
            uint64_t wait_until;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (stopping) return;
                const uint64_t now = monotonic_us();
                uint64_t deadline = next_console_read;
                uint32_t d;
                if (session->poll_timeout(d)) deadline = std::min(deadline, monotonic_deadline(d, now));
                wait_until = detail::bounded_wait(deadline, now);
            }
            const Waiter::Result why = waiter.wait(wait_until);

            bool input_changed = false;
            bool session_changed = false;
            ds5e_state input{};
            uint8_t input_state = 0;
            uint32_t session_id = 0;
            Endpoint host;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (stopping) return;
                const uint64_t now64 = monotonic_us();
                const uint32_t now = session_clock(now64);
                if (why == Waiter::Result::Readable) receive(now);
                session->handle_timeout(now);
                if (now64 >= next_console_read) {
                    // The console reads the controller: the board's input goes out in a report.
                    ++stats.console_reads;
                    session->note_state_sent(now);
                    const ds5e_state& current = session->input();
                    if (!same_input(current, console_input) || session->input_state() != console_input_state) {
                        console_input = current;
                        console_input_state = session->input_state();
                        input_changed = true;
                    }
                    next_console_read += kConsolePollUs;
                    if (next_console_read <= now64) next_console_read = now64 + kConsolePollUs;  // fell behind
                }
                if (session->session_id() != reported_session) {
                    reported_session = session->session_id();
                    session_changed = true;
                }
                input = console_input;
                input_state = console_input_state;
                session_id = reported_session;
                host = session->session_host();
                flush();
            }
            if (session_changed && options.on_session) options.on_session(session_id, host);
            if (input_changed && options.on_input) options.on_input(input, input_state);
        }
    }

    Options                        options;
    std::optional<TimerResolution> resolution;
    UdpSocket                      socket;
    Waiter                         waiter;

    mutable std::mutex            mutex;
    std::unique_ptr<BoardSession> session;
    ds5e_state                    console_input{};
    uint8_t                       console_input_state = DS5E_INPUT_NEUTRAL;
    uint64_t                      next_console_read = 0;
    uint32_t                      reported_session = 0;
    Stats                         stats;
    bool                          stopping = false;
    std::thread                   thread;
};

VirtualBoard::VirtualBoard(const Options& options) : impl_(std::make_unique<Impl>(options)) {}

VirtualBoard::~VirtualBoard() = default;

Endpoint VirtualBoard::local_endpoint() const { return impl_->socket.local_endpoint(); }

ds5e_state VirtualBoard::input() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->session->input();
}

uint8_t VirtualBoard::input_state() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->session->input_state();
}

uint32_t VirtualBoard::session_id() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->session->session_id();
}

VirtualBoard::Stats VirtualBoard::stats() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->stats;
}

void VirtualBoard::set_output_report(const uint8_t* report, size_t length)
{
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->session->set_output_report(report, length, session_clock(monotonic_us()));
    }
    impl_->waiter.wake();  // the FEEDBACK may be due before the deadline the thread waits for
}

void VirtualBoard::set_haptics(uint8_t left, uint8_t right)
{
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->session->set_haptics(left, right, session_clock(monotonic_us()));
    }
    impl_->waiter.wake();
}

void VirtualBoard::reboot()
{
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->power_on(monotonic_us());
    }
    impl_->waiter.wake();
}

}  // namespace ds5e
