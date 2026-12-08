// IPv4 UDP for the SDK. MIT License.
#include "ds5e/net.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <system_error>

#include "ds5e/clock.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <windows.h>

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#ifndef SIO_UDP_NETRESET
#define SIO_UDP_NETRESET _WSAIOW(IOC_VENDOR, 15)
#endif
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#else
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#endif

namespace ds5e {
namespace {

sockaddr_in to_sockaddr(const Endpoint& e)
{
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(e.port);
    a.sin_addr.s_addr = htonl(e.ip);
    return a;
}

Endpoint from_sockaddr(const sockaddr_in& a) { return Endpoint{ntohl(a.sin_addr.s_addr), ntohs(a.sin_port)}; }

#ifdef _WIN32

int last_error() { return WSAGetLastError(); }

[[noreturn]] void fail(int error, const char* what) { throw std::system_error(error, std::system_category(), what); }

void start_winsock()
{
    static const int result = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data);
    }();
    if (result != 0) fail(result, "WSAStartup");
}

SOCKET as_socket(uintptr_t handle) { return static_cast<SOCKET>(handle); }

#else

int last_error() { return errno; }

[[noreturn]] void fail(int error, const char* what) { throw std::system_error(error, std::generic_category(), what); }

int as_fd(uintptr_t handle) { return static_cast<int>(handle); }

[[maybe_unused]] void set_flags(int fd)
{
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
}

#endif

}  // namespace

// ---- Endpoints --------------------------------------------------------------------------------

std::optional<Endpoint> parse_endpoint(std::string_view text, uint16_t default_port)
{
    uint32_t ip = 0;
    size_t i = 0;
    auto digit = [&](size_t at) { return at < text.size() && text[at] >= '0' && text[at] <= '9'; };
    for (int octet = 0; octet < 4; ++octet) {
        if (octet) {
            if (i >= text.size() || text[i] != '.') return std::nullopt;
            ++i;
        }
        const size_t start = i;
        uint32_t value = 0;
        while (digit(i) && i - start < 3) value = value * 10 + static_cast<uint32_t>(text[i++] - '0');
        if (i == start || value > 255) return std::nullopt;
        ip = ip << 8 | value;
    }
    uint32_t port = default_port;
    if (i < text.size()) {
        if (text[i] != ':') return std::nullopt;
        const size_t start = ++i;
        port = 0;
        while (digit(i)) {
            port = port * 10 + static_cast<uint32_t>(text[i++] - '0');
            if (port > 65535) return std::nullopt;
        }
        if (i == start || i != text.size()) return std::nullopt;
    }
    return Endpoint{ip, static_cast<uint16_t>(port)};
}

std::string to_string(const Endpoint& e)
{
    char text[24];
    std::snprintf(text, sizeof text, "%u.%u.%u.%u:%u", e.ip >> 24, (e.ip >> 16) & 0xFF, (e.ip >> 8) & 0xFF,
                  e.ip & 0xFF, static_cast<unsigned>(e.port));
    return text;
}

// ---- UdpSocket --------------------------------------------------------------------------------

UdpSocket::UdpSocket(const Endpoint& bind_to, bool broadcast)
{
    const sockaddr_in address = to_sockaddr(bind_to);
#ifdef _WIN32
    start_winsock();
    const SOCKET s = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) fail(last_error(), "socket");
    handle_ = static_cast<uintptr_t>(s);
    // A report that an earlier datagram's peer was unreachable, or its hop limit ran out, would
    // otherwise fail a later receive.
    BOOL report = FALSE;
    DWORD returned = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &report, sizeof report, nullptr, 0, &returned, nullptr, nullptr);
    WSAIoctl(s, SIO_UDP_NETRESET, &report, sizeof report, nullptr, 0, &returned, nullptr, nullptr);
    u_long nonblocking = 1;
    const BOOL on = TRUE;
    // Exclusive use of the address before the bind: no other socket can take its datagrams.
    if (ioctlsocket(s, static_cast<long>(FIONBIO), &nonblocking) != 0
        || setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof on) != 0
        || (broadcast && setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof on) != 0)
        || ::bind(s, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
        const int error = last_error();
        close();
        fail(error, "bind");
    }
#else
#ifdef SOCK_NONBLOCK
    const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_UDP);
    if (fd < 0) fail(last_error(), "socket");
#else
    const int fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) fail(last_error(), "socket");
    set_flags(fd);
#endif
    handle_ = static_cast<uintptr_t>(fd);
    const int on = 1;
    if ((broadcast && setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof on) != 0)
        || ::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
        const int error = last_error();
        close();
        fail(error, "bind");
    }
#endif
}

UdpSocket::~UdpSocket() { close(); }

UdpSocket::UdpSocket(UdpSocket&& other) noexcept : handle_(other.handle_) { other.handle_ = kInvalid; }

UdpSocket& UdpSocket::operator=(UdpSocket&& other) noexcept
{
    if (this != &other) {
        close();
        handle_ = other.handle_;
        other.handle_ = kInvalid;
    }
    return *this;
}

void UdpSocket::close()
{
    if (!is_open()) return;
#ifdef _WIN32
    closesocket(as_socket(handle_));
#else
    ::close(as_fd(handle_));
#endif
    handle_ = kInvalid;
}

Endpoint UdpSocket::local_endpoint() const
{
    sockaddr_in a{};
#ifdef _WIN32
    int length = sizeof a;
    if (getsockname(as_socket(handle_), reinterpret_cast<sockaddr*>(&a), &length) != 0) return Endpoint{};
#else
    socklen_t length = sizeof a;
    if (getsockname(as_fd(handle_), reinterpret_cast<sockaddr*>(&a), &length) != 0) return Endpoint{};
#endif
    return from_sockaddr(a);
}

bool UdpSocket::send_to(const Endpoint& to, const void* data, size_t size)
{
    const sockaddr_in a = to_sockaddr(to);
#ifdef _WIN32
    return sendto(as_socket(handle_), static_cast<const char*>(data), static_cast<int>(size), 0,
                  reinterpret_cast<const sockaddr*>(&a), sizeof a) != SOCKET_ERROR;
#else
    for (;;) {
        const ssize_t n = ::sendto(as_fd(handle_), data, size, 0, reinterpret_cast<const sockaddr*>(&a), sizeof a);
        if (n >= 0) return true;
        if (errno != EINTR) return false;
    }
#endif
}

UdpSocket::Receive UdpSocket::receive_from(Endpoint& from, void* buffer, size_t capacity, size_t& size)
{
    sockaddr_in a{};
#ifdef _WIN32
    int length = sizeof a;
    const int n = recvfrom(as_socket(handle_), static_cast<char*>(buffer), static_cast<int>(capacity), 0,
                           reinterpret_cast<sockaddr*>(&a), &length);
    if (n == SOCKET_ERROR) return last_error() == WSAEWOULDBLOCK ? Receive::Nothing : Receive::Failed;
#else
    iovec io{buffer, capacity};
    msghdr message{};
    message.msg_name = &a;
    message.msg_namelen = sizeof a;
    message.msg_iov = &io;
    message.msg_iovlen = 1;
    ssize_t n;
    do {
        n = recvmsg(as_fd(handle_), &message, 0);
    } while (n < 0 && errno == EINTR);
    if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? Receive::Nothing : Receive::Failed;
    if (message.msg_flags & MSG_TRUNC) return Receive::Failed;
#endif
    from = from_sockaddr(a);
    size = static_cast<size_t>(n);
    return Receive::Datagram;
}

// ---- Waiter -----------------------------------------------------------------------------------

#ifdef _WIN32

struct Waiter::Impl {
    SOCKET   socket = INVALID_SOCKET;
    WSAEVENT readable = WSA_INVALID_EVENT;
    HANDLE   woken = nullptr;
    HANDLE   timer = nullptr;

    ~Impl()
    {
        if (readable != WSA_INVALID_EVENT) {
            WSAEventSelect(socket, nullptr, 0);
            WSACloseEvent(readable);
        }
        if (woken) CloseHandle(woken);
        if (timer) CloseHandle(timer);
    }
};

Waiter::Waiter(const UdpSocket& socket) : impl_(std::make_unique<Impl>())
{
    impl_->socket = as_socket(socket.native_handle());
    impl_->readable = WSACreateEvent();
    if (impl_->readable == WSA_INVALID_EVENT) fail(last_error(), "WSACreateEvent");
    if (WSAEventSelect(impl_->socket, impl_->readable, FD_READ) != 0) fail(last_error(), "WSAEventSelect");
    impl_->woken = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!impl_->woken) fail(static_cast<int>(GetLastError()), "CreateEvent");
    // High resolution (Windows 10 1803 on) lands within about a millisecond of its time whatever
    // the system tick; before that, an ordinary timer, which ends on the tick.
    impl_->timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!impl_->timer) impl_->timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    if (!impl_->timer) fail(static_cast<int>(GetLastError()), "CreateWaitableTimerEx");
}

Waiter::~Waiter() = default;

Waiter::Result Waiter::wait(std::optional<uint64_t> deadline_us)
{
    for (;;) {
        DWORD count = 2;
        DWORD backstop = INFINITE;
        if (deadline_us) {
            const uint64_t now = monotonic_us();
            if (now >= *deadline_us) return Result::Deadline;
            const uint64_t remaining = *deadline_us - now;
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>(remaining * 10);  // relative, in 100 ns
            SetWaitableTimer(impl_->timer, &due, 0, nullptr, nullptr, FALSE);
            count = 3;
            // Only if the timer's signal never came: the wait's own timeout, which ends on a tick.
            const uint64_t backstop_ms = remaining / 1000 + 32;
            backstop = backstop_ms < 0x7FFFFFFF ? static_cast<DWORD>(backstop_ms) : 0x7FFFFFFF;
        } else {
            CancelWaitableTimer(impl_->timer);
        }
        const HANDLE handles[3] = {impl_->woken, impl_->readable, impl_->timer};
        const DWORD r = WaitForMultipleObjects(count, handles, FALSE, backstop);
        if (r == WAIT_OBJECT_0) return Result::Woken;
        if (r == WAIT_OBJECT_0 + 1) {
            WSANETWORKEVENTS events;
            WSAEnumNetworkEvents(impl_->socket, impl_->readable, &events);  // resets the event
            return Result::Readable;
        }
        if (r == WAIT_FAILED) fail(static_cast<int>(GetLastError()), "WaitForMultipleObjects");
        // The timer or the backstop: the clock decides, so a wait never ends early.
    }
}

void Waiter::wake() { SetEvent(impl_->woken); }

#else

struct Waiter::Impl {
    int socket = -1;
    int wake_read = -1;
    int wake_write = -1;

    ~Impl()
    {
        if (wake_read >= 0) ::close(wake_read);
        if (wake_write >= 0) ::close(wake_write);
    }
};

Waiter::Waiter(const UdpSocket& socket) : impl_(std::make_unique<Impl>())
{
    impl_->socket = as_fd(socket.native_handle());
    int fds[2];
#ifdef __linux__
    if (pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0) fail(last_error(), "pipe2");
#else
    if (pipe(fds) != 0) fail(last_error(), "pipe");
    set_flags(fds[0]);
    set_flags(fds[1]);
#endif
    impl_->wake_read = fds[0];
    impl_->wake_write = fds[1];
}

Waiter::~Waiter() = default;

Waiter::Result Waiter::wait(std::optional<uint64_t> deadline_us)
{
    for (;;) {
        pollfd fds[2] = {{impl_->wake_read, POLLIN, 0}, {impl_->socket, POLLIN, 0}};
        int r;
        if (deadline_us) {
            const uint64_t now = monotonic_us();
            if (now >= *deadline_us) return Result::Deadline;
            const uint64_t remaining = *deadline_us - now;
#ifdef __linux__
            timespec timeout{};
            timeout.tv_sec = static_cast<time_t>(remaining / 1000000);
            timeout.tv_nsec = static_cast<long>(remaining % 1000000 * 1000);
            r = ppoll(fds, 2, &timeout, nullptr);
#else
            const uint64_t ms = (remaining + 999) / 1000;
            r = poll(fds, 2, ms < 0x7FFFFFFF ? static_cast<int>(ms) : 0x7FFFFFFF);
#endif
        } else {
            r = poll(fds, 2, -1);
        }
        if (r < 0) {
            if (errno == EINTR) continue;
            fail(last_error(), "poll");
        }
        if (fds[0].revents & POLLIN) {
            char drained[64];
            while (::read(impl_->wake_read, drained, sizeof drained) > 0) {
            }
            return Result::Woken;
        }
        if (fds[1].revents) return Result::Readable;
        // A timeout: the clock decides, so a wait never ends early.
    }
}

void Waiter::wake()
{
    const char one = 1;
    // A full pipe already holds a wake.
    const ssize_t written = ::write(impl_->wake_write, &one, 1);
    (void)written;
}

#endif

}  // namespace ds5e
