// The host's side of the USB setup mode (docs/setup-protocol.md). MIT License.
#pragma once

#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "ds5e/hid.hpp"
#include "ds5e/setup.hpp"

namespace ds5e {

// Boards in setup mode on this computer's USB: vendor 0x1209, usage page 0xFF5E, usage 1 and the
// product string "ds5e setup", with any product ID (the test PID it uses is shared with others).
std::vector<HidDeviceInfo> find_setup_boards();

// A board that does not answer as the spec says, or refused what it was asked.
class SetupError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

const char* setup_result_name(uint8_t result);

// A board in setup mode, over its feature reports. Every call throws SetupError on failure.
class SetupClient {
public:
    explicit SetupClient(FeatureReports& reports) : reports_(reports) {}

    ds5e_setup_info   info();    // checks the magic and the version
    ds5e_setup_config config();  // the pending config
    void write_config(const ds5e_setup_config& config);
    void write_key(const uint8_t key[DS5E_KEY_SIZE]);  // 32 zero bytes: no key

    // SAVE or ERASE, then INFO until the board is no longer busy: the result, DS5E_SETUP_OK or an
    // error code. Throws if the board stays busy past the timeout.
    uint8_t save(std::chrono::milliseconds timeout = std::chrono::milliseconds(2000));
    uint8_t erase(std::chrono::milliseconds timeout = std::chrono::milliseconds(2000));
    void discard();
    void reboot(bool bootloader);

    // Spec §5, steps 2 to 5: checks the setup, writes it, saves it, and reads back that the board
    // stored exactly that. Throws SetupError with the reason otherwise.
    void apply(const BoardSetup& setup);

private:
    void command(uint8_t c);
    uint8_t run(uint8_t c, std::chrono::milliseconds timeout);

    FeatureReports& reports_;
};

}  // namespace ds5e
