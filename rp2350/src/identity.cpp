// Board identity derived from the RP2350's 64-bit QSPI flash unique ID. MIT License.
#include "identity.h"

#include "pico/unique_id.h"

namespace identity {
namespace {

pico_unique_board_id_t read_uid()
{
    static bool                   cached = false;
    static pico_unique_board_id_t uid = {};
    if (!cached) {
        pico_get_unique_board_id(&uid);
        cached = true;
    }
    return uid;
}

}  // namespace

uint64_t board_id()
{
    const pico_unique_board_id_t uid = read_uid();
    uint64_t                     id = 0;
    for (int i = 0; i < 8; ++i) {
        id = (id << 8) | uid.id[i];
    }
    return id;
}

void mac(uint8_t out[6])
{
    const pico_unique_board_id_t uid = read_uid();
    // Locally-administered (bit 1 = 1), unicast (bit 0 = 0) MAC from the flash UID.
    out[0] = static_cast<uint8_t>(((uid.id[0] ^ uid.id[2]) & 0xFEu) | 0x02u);
    out[1] = static_cast<uint8_t>(uid.id[1] ^ uid.id[3]);
    out[2] = uid.id[4];
    out[3] = uid.id[5];
    out[4] = uid.id[6];
    out[5] = uid.id[7];
}

}  // namespace identity
