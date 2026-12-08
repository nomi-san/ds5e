// Finding boards on the network (spec §9). MIT License.
#pragma once

#include <cstdint>
#include <vector>

#include "ds5e/discovery.hpp"
#include "ds5e/net.hpp"

namespace ds5e {

// Sends HELLO to `target` three times and collects the boards that answer within `duration_ms`.
// The limited broadcast leaves through one interface only on Windows; a subnet's own broadcast
// address (192.168.1.255) or a board's address reaches further. Throws std::system_error.
std::vector<Discovery::Found> discover(const Endpoint& target = Endpoint{kLimitedBroadcast, DS5E_DEFAULT_PORT},
                                       uint32_t duration_ms = 500);

}  // namespace ds5e
