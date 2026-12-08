// The host side over UDP. MIT License.
#include "ds5e/host.hpp"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "ds5e/clock.hpp"
#include "ds5e/nonce.hpp"
#include "ds5e/random.hpp"
#include "io_thread.hpp"

namespace ds5e {

struct Host::Impl {
    struct Board {
        BoardId     id;
        Endpoint    address;
        HostSession session;

        Board(BoardId board, const Endpoint& at, const HostSession::Options& options, const uint8_t* seed)
            : id(board), address(at), session(at, options, seed)
        {
        }
    };

    explicit Impl(const Options& o) : options(o), socket(o.bind), waiter(socket)
    {
        if (options.raise_timer_resolution) resolution.emplace();
        thread = std::thread([this] { run(); });
    }

    ~Impl()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            const uint32_t now = session_clock(monotonic_us());
            std::vector<Event> dropped;
            for (auto& b : boards) {
                b->session.stop(now);
                flush(*b, dropped);
            }
            stopping = true;
        }
        waiter.wake();
        if (thread.joinable()) thread.join();
    }

    Board* find(BoardId id)
    {
        for (auto& b : boards) {
            if (b->id == id) return b.get();
        }
        return nullptr;
    }

    Board* find(const Endpoint& from)
    {
        for (auto& b : boards) {
            if (b->address == from) return b.get();
        }
        return nullptr;
    }

    // Under the lock: sends what the session queued and collects its events.
    void flush(Board& b, std::vector<Event>& events)
    {
        Transmit t;
        while (b.session.poll_transmit(t)) {
            if (socket.send_to(t.to, t.data, t.length))
                ++stats.sent;
            else
                ++stats.send_failed;
        }
        Event e;
        e.board = b.id;
        while (b.session.poll_event(e.event)) events.push_back(e);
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
            Board* b = find(from);
            if (!b) {
                ++stats.unknown_source;
                continue;
            }
            b->session.handle_datagram(from, buffer, size, now);
        }
    }

    std::optional<uint64_t> next_deadline(uint64_t now) const
    {
        std::optional<uint64_t> earliest;
        for (const auto& b : boards) {
            uint32_t d;
            if (!b->session.poll_timeout(d)) continue;
            const uint64_t at = monotonic_deadline(d, now);
            if (!earliest || at < *earliest) earliest = at;
        }
        return earliest;
    }

    void run()
    {
        detail::name_io_thread("ds5e host");
        std::vector<Event> deliver;
        for (;;) {
            uint64_t wait_until;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (stopping) return;
                const uint64_t now = monotonic_us();
                const std::optional<uint64_t> deadline = next_deadline(now);
                wait_until = detail::bounded_wait(deadline ? *deadline : UINT64_MAX, now);
            }
            const Waiter::Result why = waiter.wait(wait_until);
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (stopping) return;
                // The pass runs on a reading taken after the wait, so the deadline it woke for is due.
                const uint32_t now = session_clock(monotonic_us());
                switch (why) {
                case Waiter::Result::Deadline: ++stats.passes_deadline; break;
                case Waiter::Result::Readable: ++stats.passes_datagram; break;
                case Waiter::Result::Woken: ++stats.passes_wake; break;
                }
                deliver.swap(pending);  // what the calls produced comes first
                if (why == Waiter::Result::Readable) receive(now);
                for (auto& b : boards) {
                    b->session.handle_timeout(now);
                    flush(*b, deliver);
                }
            }
            if (options.on_event) {
                for (const Event& e : deliver) options.on_event(e);
            }
            deliver.clear();
        }
    }

    Options                        options;
    std::optional<TimerResolution> resolution;
    UdpSocket                      socket;
    Waiter                         waiter;

    mutable std::mutex                  mutex;
    std::vector<std::unique_ptr<Board>> boards;
    std::vector<Event>                  pending;  // events from calls, delivered by the I/O thread
    BoardId                             next_id = 1;
    Stats                               stats;
    bool                                stopping = false;
    std::thread                         thread;
};

Host::Host() : Host(Options()) {}

Host::Host(const Options& options) : impl_(std::make_unique<Impl>(options)) {}

Host::~Host() = default;

Host::BoardId Host::add_board(const BoardConfig& config)
{
    uint8_t seed[NonceSource::kSeedSize];
    random_bytes(seed, sizeof seed);
    HostSession::Options options = config.session;
    if (config.development) options.allow_development = true;
    Impl& impl = *impl_;
    BoardId id = 0;
    {
        std::lock_guard<std::mutex> lock(impl.mutex);
        if (impl.find(config.address)) return 0;  // one session per board address
        id = impl.next_id++;
        auto b = std::make_unique<Impl::Board>(id, config.address, options, seed);
        if (config.development)
            b->session.set_development_mode();
        else
            b->session.set_key(config.key);
        b->session.start(session_clock(monotonic_us()));
        impl.flush(*b, impl.pending);
        impl.boards.push_back(std::move(b));
    }
    impl.waiter.wake();  // a new deadline, and events to deliver
    return id;
}

bool Host::remove_board(BoardId board)
{
    Impl& impl = *impl_;
    {
        std::lock_guard<std::mutex> lock(impl.mutex);
        const auto it = std::find_if(impl.boards.begin(), impl.boards.end(),
                                     [board](const std::unique_ptr<Impl::Board>& b) { return b->id == board; });
        if (it == impl.boards.end()) return false;
        (*it)->session.stop(session_clock(monotonic_us()));
        impl.flush(**it, impl.pending);
        impl.boards.erase(it);
    }
    impl.waiter.wake();
    return true;
}

bool Host::set_state(BoardId board, const ds5e_state& state)
{
    Impl& impl = *impl_;
    std::lock_guard<std::mutex> lock(impl.mutex);
    Impl::Board* b = impl.find(board);
    if (!b) return false;
    b->session.set_state(state, session_clock(monotonic_us()));
    const size_t events = impl.pending.size();
    impl.flush(*b, impl.pending);
    if (impl.pending.size() != events) impl.waiter.wake();  // a new handshake (seq about to wrap)
    return true;
}

HostSession::Link Host::link(BoardId board) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    Impl::Board* b = impl_->find(board);
    return b ? b->session.link() : HostSession::Link::Idle;
}

Endpoint Host::local_endpoint() const { return impl_->socket.local_endpoint(); }

Host::Stats Host::stats() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->stats;
}

}  // namespace ds5e
