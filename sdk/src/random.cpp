// The operating system's random source. MIT License.
#include "ds5e/random.hpp"

#include <cerrno>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#elif defined(__linux__)
#include <sys/random.h>
#else
#include <unistd.h>
#endif

namespace ds5e {

void random_bytes(void* out, size_t size)
{
    auto* p = static_cast<unsigned char*>(out);
#ifdef _WIN32
    while (size) {
        const ULONG n = size > 0x100000 ? 0x100000 : static_cast<ULONG>(size);
        const NTSTATUS status = BCryptGenRandom(nullptr, p, n, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if (!BCRYPT_SUCCESS(status)) throw std::system_error(static_cast<int>(status), std::system_category(), "BCryptGenRandom");
        p += n;
        size -= n;
    }
#elif defined(__linux__)
    while (size) {
        const ssize_t n = getrandom(p, size, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw std::system_error(errno, std::generic_category(), "getrandom");
        }
        p += n;
        size -= static_cast<size_t>(n);
    }
#else
    while (size) {
        const size_t n = size > 256 ? 256 : size;  // getentropy's limit per call
        if (getentropy(p, n) != 0) throw std::system_error(errno, std::generic_category(), "getentropy");
        p += n;
        size -= n;
    }
#endif
}

}  // namespace ds5e
