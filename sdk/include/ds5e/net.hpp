// IPv4 UDP for the SDK: endpoint text, a non-blocking socket, and the wait its loops use. MIT License.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "ds5e/protocol.h"
#include "ds5e/types.hpp"

namespace ds5e {

constexpr uint32_t kAnyAddress = 0;
constexpr uint32_t kLoopback = 0x7F000001u;
constexpr uint32_t kLimitedBroadcast = 0xFFFFFFFFu;

// "192.168.1.50" or "192.168.1.50:9555"; without a port, `default_port`.
std::optional<Endpoint> parse_endpoint(std::string_view text, uint16_t default_port = DS5E_DEFAULT_PORT);
std::string             to_string(const Endpoint& endpoint);

class UdpSocket {
public:
    enum class Receive : uint8_t {
        Datagram,  // one datagram, `size` bytes, from `from`
        Nothing,   // none waiting
        Failed,    // an error report or an oversized datagram, consumed; try again
    };

    UdpSocket() = default;
    // A non-blocking IPv4 UDP socket bound to `bind` (port 0: the system's pick). On Windows an
    // ICMP "port unreachable" does not fail later receives. Throws std::system_error.
    explicit UdpSocket(const Endpoint& bind, bool broadcast = false);
    ~UdpSocket();
    UdpSocket(UdpSocket&& other) noexcept;
    UdpSocket& operator=(UdpSocket&& other) noexcept;
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    bool     is_open() const { return handle_ != kInvalid; }
    Endpoint local_endpoint() const;
    bool     send_to(const Endpoint& to, const void* data, size_t size);  // false: not sent
    Receive  receive_from(Endpoint& from, void* buffer, size_t capacity, size_t& size);

    uintptr_t native_handle() const { return handle_; }  // SOCKET on Windows, a descriptor elsewhere

private:
    static constexpr uintptr_t kInvalid = ~uintptr_t{0};
    void close();

    uintptr_t handle_ = kInvalid;
};

// What the SDK's I/O threads block on: a socket that may hold a datagram, a wake from another
// thread, or a deadline. Deadlines use a high-resolution waitable timer on Windows, which lands
// within about a millisecond whatever the system tick is, and ppoll elsewhere.
class Waiter {
public:
    enum class Result : uint8_t { Readable, Woken, Deadline };

    explicit Waiter(const UdpSocket& socket);  // throws std::system_error
    ~Waiter();
    Waiter(const Waiter&) = delete;
    Waiter& operator=(const Waiter&) = delete;

    // Blocks until one of the three; `deadline_us` on monotonic_us(), none to wait without one.
    // Never returns Deadline before the deadline. A Readable socket is read until it says Nothing.
    Result wait(std::optional<uint64_t> deadline_us);
    void   wake();  // any thread; a wake with nobody waiting ends the next wait at once

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ds5e
