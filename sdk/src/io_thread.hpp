// The SDK's I/O threads. MIT License.
#pragma once

#include <cstdint>

namespace ds5e::detail {

// Names the calling thread for debuggers. Nothing here raises a thread's priority: a raise is the
// application's to take, on a measurement.
void name_io_thread(const char* name);

// How far a loop waits for the deadline it armed: never less than a millisecond (a shorter wait is
// a spin with extra steps, and a deadline that does not move stays a slow loop rather than a hot
// one) and never more than a minute.
inline uint64_t bounded_wait(uint64_t deadline, uint64_t now)
{
    constexpr uint64_t kShortest = 1000;
    constexpr uint64_t kLongest = 60000000;
    if (deadline < now + kShortest) return now + kShortest;
    if (deadline > now + kLongest) return now + kLongest;
    return deadline;
}

}  // namespace ds5e::detail
