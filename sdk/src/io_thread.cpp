// The SDK's I/O threads. MIT License.
#include "io_thread.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <pthread.h>
#endif

namespace ds5e::detail {

void name_io_thread(const char* name)
{
#ifdef _WIN32
    wchar_t wide[32];
    int i = 0;
    for (; name[i] && i < 31; ++i) wide[i] = static_cast<wchar_t>(name[i]);
    wide[i] = 0;
    SetThreadDescription(GetCurrentThread(), wide);
#elif defined(__linux__)
    char shortened[16];  // the kernel keeps 15 characters
    int i = 0;
    for (; name[i] && i < 15; ++i) shortened[i] = name[i];
    shortened[i] = 0;
    pthread_setname_np(pthread_self(), shortened);
#else
    (void)name;
#endif
}

}  // namespace ds5e::detail
