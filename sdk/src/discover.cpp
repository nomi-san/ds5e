// Finding boards on the network. MIT License.
#include "ds5e/discover.hpp"

#include <algorithm>
#include <optional>

#include "ds5e/clock.hpp"

namespace ds5e {

std::vector<Discovery::Found> discover(const Endpoint& target, uint32_t duration_ms)
{
    UdpSocket socket(Endpoint{kAnyAddress, 0}, true);
    Waiter waiter(socket);
    Discovery discovery;
    std::vector<Discovery::Found> found;
    const uint64_t start = monotonic_us();
    const uint64_t end = start + uint64_t{duration_ms} * 1000;
    discovery.start(target, session_clock(start));
    uint8_t buffer[2048];
    for (;;) {
        Transmit t;
        while (discovery.poll_transmit(t)) socket.send_to(t.to, t.data, t.length);
        Discovery::Found f;
        while (discovery.poll_found(f)) found.push_back(f);

        uint64_t now = monotonic_us();
        if (now >= end) return found;
        uint64_t deadline = end;
        uint32_t d;
        if (discovery.poll_timeout(d)) deadline = std::min(deadline, monotonic_deadline(d, now));
        waiter.wait(deadline);

        now = monotonic_us();
        for (;;) {
            Endpoint from;
            size_t size = 0;
            const UdpSocket::Receive r = socket.receive_from(from, buffer, sizeof buffer, size);
            if (r == UdpSocket::Receive::Nothing) break;
            if (r == UdpSocket::Receive::Datagram) discovery.handle_datagram(from, buffer, size, session_clock(now));
        }
        discovery.handle_timeout(session_clock(now));
    }
}

}  // namespace ds5e
