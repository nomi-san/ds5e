// ds5e host SDK. MIT License.
#pragma once

#include <ds5e/protocol.h>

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

}  // namespace ds5e
