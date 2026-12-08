// Monotonic time, and the Windows timer resolution the SDK's waits depend on. MIT License.
#pragma once

#include <cstdint>

namespace ds5e {

// Microseconds on the monotonic clock: QueryPerformanceCounter on Windows, CLOCK_MONOTONIC elsewhere.
uint64_t monotonic_us() noexcept;

// The sessions' clock (types.hpp): the low 32 bits of monotonic_us(), wrapping every ~71 minutes.
inline uint32_t session_clock(uint64_t monotonic) { return static_cast<uint32_t>(monotonic); }

// A deadline on the sessions' clock, as a monotonic_us() time; one already due maps to `now`.
inline uint64_t monotonic_deadline(uint32_t deadline, uint64_t now)
{
    const auto ahead = static_cast<int32_t>(deadline - session_clock(now));
    return ahead <= 0 ? now : now + static_cast<uint64_t>(ahead);
}

// Holds the system timer at 1 ms while it lives. Windows only; elsewhere it does nothing.
//
// Every timeout a Windows thread waits with -- an event's, a socket poll's, a sleep -- ends on the
// system tick, about 15.6 ms unless the process asks for less, and the request is the process's
// own. The system counts requests, so each holder makes one and the last released lowers it.
//
// Windows 11 drops a raised resolution for a process it takes to be out of sight (its window
// minimized, or no window of its own while the program that started it is not in front), and
// 1 ms waits last 16 ms again. So the first holder also opts the process out of that: it reads
// the process's power-throttling state (a write replaces it whole) and adds "ignore timer
// resolution" to what the process controls, cleared. The last holder released puts the
// mechanism's two bits back as the first found them, if they still read as it left them.
class TimerResolution {
public:
    TimerResolution();
    ~TimerResolution();
    TimerResolution(const TimerResolution&) = delete;
    TimerResolution& operator=(const TimerResolution&) = delete;

    bool raised() const { return raised_; }

private:
    bool raised_ = false;
};

namespace detail {

// The process's power-throttling control and state masks, read and written whole, for tests.
// False where the system has no such state (Windows 10, other systems).
bool power_throttling(uint32_t& control, uint32_t& state);
bool set_power_throttling(uint32_t control, uint32_t state);

constexpr uint32_t kThrottleExecutionSpeed = 0x1;
constexpr uint32_t kThrottleIgnoreTimerResolution = 0x4;

}  // namespace detail

}  // namespace ds5e
