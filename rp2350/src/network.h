// Ethernet networking glue: W5500 MACRAW + ds5e::net::Stack + dev services (echo 7, log 9556).
// MIT License.
#pragma once

#include <stdint.h>

#include <ds5e/setup.hpp>

namespace network {

constexpr uint16_t kEchoPort = 7;
constexpr uint16_t kLogPort = 9556;
constexpr uint16_t kPadPort = 9557;

void begin(const ds5e::BoardSetup& setup, const uint8_t mac[6]);
void poll();

}  // namespace network
