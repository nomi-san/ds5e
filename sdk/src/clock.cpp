// Monotonic time and the Windows timer resolution. MIT License.
#include "ds5e/clock.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <timeapi.h>

#include <mutex>
#else
#include <time.h>
#endif

namespace ds5e {

#ifdef _WIN32

namespace detail {

bool power_throttling(uint32_t& control, uint32_t& state)
{
    PROCESS_POWER_THROTTLING_STATE s{};
    s.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    if (!GetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &s, sizeof s)) return false;
    control = s.ControlMask;
    state = s.StateMask;
    return true;
}

bool set_power_throttling(uint32_t control, uint32_t state)
{
    PROCESS_POWER_THROTTLING_STATE s{};
    s.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    s.ControlMask = control;
    s.StateMask = state;
    return SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &s, sizeof s) != 0;
}

}  // namespace detail

namespace {

constexpr uint32_t kTimer = detail::kThrottleIgnoreTimerResolution;

// What the process holds of TimerResolution: how many, and the mechanism's two bits as the first
// holder found them (where it set them).
struct Raised {
    int      holders = 0;
    bool     set = false;
    uint32_t found_control = 0;
    uint32_t found_state = 0;
};

std::mutex& raised_lock()
{
    static std::mutex m;
    return m;
}

Raised& process_raise()
{
    static Raised r;
    return r;
}

// Opts the process out of Windows 11's timer-resolution throttling, keeping the rest of its state.
// Measured on Windows 11 24H2 and 26H2: 1 ms waits lasted 15.5-16 ms minimized or windowless, 1-2 ms
// with this.
bool keep_honoured_out_of_sight(uint32_t& found_control, uint32_t& found_state)
{
    uint32_t control;
    uint32_t state;
    if (!detail::power_throttling(control, state)) return false;
    found_control = control & kTimer;
    found_state = state & kTimer;
    return detail::set_power_throttling(control | kTimer, state & ~kTimer);
}

// The last holder released: the two bits back as found, unless the application changed them since
// (its own choice stands), with the rest of the state as it reads now.
void leave_as_found(uint32_t found_control, uint32_t found_state)
{
    uint32_t control;
    uint32_t state;
    if (!detail::power_throttling(control, state)) return;
    if ((control & kTimer) != kTimer || (state & kTimer) != 0) return;
    detail::set_power_throttling((control & ~kTimer) | found_control, (state & ~kTimer) | found_state);
}

}  // namespace

uint64_t monotonic_us() noexcept
{
    static const int64_t frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    // Whole seconds and the rest, so the product cannot overflow.
    const int64_t seconds = counter.QuadPart / frequency;
    const int64_t rest = counter.QuadPart % frequency;
    return static_cast<uint64_t>(seconds) * 1000000u + static_cast<uint64_t>(rest * 1000000 / frequency);
}

TimerResolution::TimerResolution()
{
    {
        std::lock_guard<std::mutex> lock(raised_lock());
        Raised& r = process_raise();
        if (r.holders == 0) r.set = keep_honoured_out_of_sight(r.found_control, r.found_state);
        ++r.holders;
    }
    raised_ = timeBeginPeriod(1) == TIMERR_NOERROR;
}

TimerResolution::~TimerResolution()
{
    if (raised_) timeEndPeriod(1);
    std::lock_guard<std::mutex> lock(raised_lock());
    Raised& r = process_raise();
    if (r.holders > 0) --r.holders;
    if (r.holders == 0 && r.set) {
        r.set = false;
        leave_as_found(r.found_control, r.found_state);
    }
}

#else

namespace detail {

bool power_throttling(uint32_t&, uint32_t&) { return false; }
bool set_power_throttling(uint32_t, uint32_t) { return false; }

}  // namespace detail

uint64_t monotonic_us() noexcept
{
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<uint64_t>(now.tv_sec) * 1000000u + static_cast<uint64_t>(now.tv_nsec) / 1000u;
}

TimerResolution::TimerResolution() = default;

TimerResolution::~TimerResolution() = default;

#endif

}  // namespace ds5e
