// The board's setup in flash. MIT License.
#include "storage.h"

#include <avr/eeprom.h>
#include <string.h>

namespace storage {
namespace {

constexpr uintptr_t kAddress = 0;  // the record starts the emulated EEPROM

}  // namespace

bool load(ds5e::BoardSetup& setup, uint32_t& saves)
{
    uint8_t record[ds5e::SetupRecord::kSize];
    eeprom_read_block(record, reinterpret_cast<const void*>(kAddress), sizeof record);
    setup = ds5e::BoardSetup();
    saves = 0;
    return ds5e::SetupRecord::decode(record, sizeof record, setup, saves);
}

bool store(const uint8_t record[ds5e::SetupRecord::kSize])
{
    eeprom_write_block(record, reinterpret_cast<void*>(kAddress), ds5e::SetupRecord::kSize);
    uint8_t back[ds5e::SetupRecord::kSize];
    eeprom_read_block(back, reinterpret_cast<const void*>(kAddress), sizeof back);
    return memcmp(back, record, sizeof back) == 0;
}

}  // namespace storage
