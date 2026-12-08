// ds5e host SDK. MIT License.
#pragma once

#include <ds5e/protocol.h>

#include <cstdint>
#include <string_view>

namespace ds5e {

struct Version {
    int major;
    int minor;
    int patch;
};

// Version of this SDK build.
Version sdk_version() noexcept;

// Protocol major version this SDK speaks.
inline constexpr unsigned protocol_version = DS5E_PROTOCOL_VERSION;

// A board's key written as 64 hex digits. False, and `key` untouched, for anything else.
inline bool parse_key(std::string_view hex, uint8_t key[DS5E_KEY_SIZE])
{
    if (hex.size() != 2 * DS5E_KEY_SIZE) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    uint8_t parsed[DS5E_KEY_SIZE];
    for (size_t i = 0; i < DS5E_KEY_SIZE; ++i) {
        const int hi = nibble(hex[2 * i]);
        const int lo = nibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        parsed[i] = static_cast<uint8_t>(hi << 4 | lo);
    }
    for (size_t i = 0; i < DS5E_KEY_SIZE; ++i) key[i] = parsed[i];
    return true;
}

}  // namespace ds5e
