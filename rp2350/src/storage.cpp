// Board setup record persisted in QSPI flash (4 MB - 4 KB sector). MIT License.
#include "storage.h"

#include <string.h>

#include "hardware/flash.h"
#include "hardware/regs/addressmap.h"
#include "hardware/sync.h"

namespace storage {
namespace {

// Reserve the last 4 KB sector of the standard 4 MB Pico 2 flash window so the stored setup
// survives UF2 firmware updates and works identically on 4 MB and 16 MB RP2350 boards.
constexpr uint32_t kFlashOffset = PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE;

static_assert(ds5e::SetupRecord::kSize <= FLASH_PAGE_SIZE, "SetupRecord must fit in one 256-byte flash page");

}  // namespace

bool load(ds5e::BoardSetup& setup, uint32_t& saves)
{
    const uint8_t* flash_ptr = reinterpret_cast<const uint8_t*>(XIP_BASE + kFlashOffset);
    uint8_t        record[ds5e::SetupRecord::kSize];
    memcpy(record, flash_ptr, sizeof(record));
    setup = ds5e::BoardSetup();
    saves = 0;
    return ds5e::SetupRecord::decode(record, sizeof(record), setup, saves);
}

bool store(const uint8_t record[ds5e::SetupRecord::kSize])
{
    uint8_t page[FLASH_PAGE_SIZE];
    memset(page, 0xFF, sizeof(page));
    memcpy(page, record, ds5e::SetupRecord::kSize);

    const uint32_t saved = save_and_disable_interrupts();
    flash_range_erase(kFlashOffset, FLASH_SECTOR_SIZE);
    flash_range_program(kFlashOffset, page, sizeof(page));
    restore_interrupts(saved);

    const uint8_t* flash_ptr = reinterpret_cast<const uint8_t*>(XIP_BASE + kFlashOffset);
    return memcmp(flash_ptr, record, ds5e::SetupRecord::kSize) == 0;
}

}  // namespace storage
