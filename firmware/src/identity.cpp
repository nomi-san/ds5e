// What tells this board apart. MIT License.
#include "identity.h"

#include <Arduino.h>

namespace identity {

uint64_t board_id()
{
    return static_cast<uint64_t>(HW_OCOTP_CFG1) << 32 | HW_OCOTP_CFG0;
}

void mac_address(uint8_t mac[6])
{
    const uint32_t high = HW_OCOTP_MAC1;
    const uint32_t low = HW_OCOTP_MAC0;
    mac[0] = static_cast<uint8_t>(high >> 8);
    mac[1] = static_cast<uint8_t>(high);
    mac[2] = static_cast<uint8_t>(low >> 24);
    mac[3] = static_cast<uint8_t>(low >> 16);
    mac[4] = static_cast<uint8_t>(low >> 8);
    mac[5] = static_cast<uint8_t>(low);
}

}  // namespace identity
