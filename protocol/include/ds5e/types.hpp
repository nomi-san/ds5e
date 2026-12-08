// Plain types shared by the ds5e sans-IO session logic. MIT License.
#pragma once

#include <cstddef>
#include <cstdint>

#include "ds5e/protocol.h"

namespace ds5e {

// An IPv4 UDP endpoint. The session logic only compares and copies these.
struct Endpoint {
    uint32_t ip = 0;  // host byte order
    uint16_t port = 0;

    bool operator==(const Endpoint& o) const { return ip == o.ip && port == o.port; }
    bool operator!=(const Endpoint& o) const { return !(*this == o); }
};

// A datagram the caller should send.
struct Transmit {
    Endpoint to;
    uint16_t length = 0;
    uint8_t  data[DS5E_MAX_DATAGRAM] = {};
};

// Times are microseconds on a free-running 32-bit clock that wraps every ~71 minutes. Comparisons
// are wrap-safe for times less than ~35 minutes apart.
inline bool time_reached(uint32_t now_us, uint32_t deadline_us)
{
    return static_cast<int32_t>(now_us - deadline_us) >= 0;
}

inline uint32_t earlier(uint32_t a_us, uint32_t b_us)
{
    return static_cast<int32_t>(a_us - b_us) <= 0 ? a_us : b_us;
}

inline uint32_t later(uint32_t a_us, uint32_t b_us)
{
    return static_cast<int32_t>(a_us - b_us) >= 0 ? a_us : b_us;
}

// Why a session dropped a datagram, for logs and tests.
enum class Drop : uint8_t {
    None,
    Malformed,       // failed wire validation (spec §4); the session's last_wire_error() says how
    WrongSource,     // host: not sent by the board
    UnexpectedType,  // well formed, but not expected in the current phase
    StaleNonce,      // board: OPEN with an unknown, used or expired board_nonce
    NonceMismatch,   // host: OPENED that does not answer our OPEN
    Incompatible,    // host: CHALLENGE without a common version or with an unusable auth mode
    UnknownSession,  // a session message for a session other than the current one
    StaleSeq,        // seq not greater than the last accepted one
    RateLimited,     // board: over the discovery limit (spec §9)
};

inline const char* to_string(Drop d)
{
    switch (d) {
    case Drop::None: return "none";
    case Drop::Malformed: return "malformed";
    case Drop::WrongSource: return "wrong source";
    case Drop::UnexpectedType: return "unexpected type";
    case Drop::StaleNonce: return "stale nonce";
    case Drop::NonceMismatch: return "nonce mismatch";
    case Drop::Incompatible: return "incompatible";
    case Drop::UnknownSession: return "unknown session";
    case Drop::StaleSeq: return "stale seq";
    case Drop::RateLimited: return "rate limited";
    }
    return "?";
}

// Fixed-capacity FIFO where sans-IO outputs wait for the caller to poll them.
template <typename T, size_t N>
class Ring {
public:
    bool push(const T& v)
    {
        if (count_ == N) return false;
        items_[(head_ + count_) % N] = v;
        ++count_;
        return true;
    }
    void push_overwrite(const T& v)  // drops the oldest item when full
    {
        if (count_ == N) {
            head_ = (head_ + 1) % N;
            --count_;
        }
        push(v);
    }
    bool pop(T& out)
    {
        if (!count_) return false;
        out = items_[head_];
        head_ = (head_ + 1) % N;
        --count_;
        return true;
    }
    size_t size() const { return count_; }
    void clear() { head_ = count_ = 0; }

private:
    T      items_[N];
    size_t head_ = 0;
    size_t count_ = 0;
};

}  // namespace ds5e
