// USB setup mode (docs/setup-protocol.md), sans-IO. MIT License.
//
// SetupBoard is the board's side. The firmware hands it the HID feature-report requests from USB1,
// in interrupt context (it neither waits nor touches flash), and from its main loop carries out the
// action it asks for: writing the setup record to flash, or restarting. check_setup() and
// setup_key_id() are the same for hosts, so that a host can check a setup before it writes it.
#pragma once

#include <cstddef>
#include <cstdint>

#include "ds5e/setup.h"

namespace ds5e {

// What a board stores, and normal mode runs with.
struct BoardSetup {
    ds5e_setup_config config{};  // address 0.0.0.0: not set up
    uint8_t           key[DS5E_KEY_SIZE] = {};
    bool              has_key = false;

    bool set_up() const;  // an address is set
};

bool same_setup(const BoardSetup& a, const BoardSetup& b);

// Spec §4: DS5E_SETUP_OK, or the error of the first rule the setup breaks.
uint8_t check_setup(const BoardSetup& setup);

// Spec §3.3: the first 8 bytes of HMAC-SHA256(key, "ds5e key id").
void setup_key_id(const uint8_t key[DS5E_KEY_SIZE], uint8_t id[DS5E_SETUP_KEY_ID_SIZE]);

// Spec §2.1.
extern const uint8_t kSetupReportDescriptor[47];

// The record a board keeps in flash: its setup and how often it was written, with a check.
struct SetupRecord {
    static constexpr size_t kSize = 84;
    static void encode(const BoardSetup& setup, uint32_t saves, uint8_t out[kSize]);
    // False for anything but an intact record: erased flash, another version, a bad check.
    static bool decode(const uint8_t* in, size_t length, BoardSetup& setup, uint32_t& saves);
};

class SetupBoard {
public:
    struct Identity {
        uint64_t board_id = 0;
        uint32_t firmware_version = 0;
        uint8_t  mac[6] = {};
    };
    enum class Action : uint8_t { None, Write, Reboot, Bootloader };

    // stored: the setup flash holds (an empty BoardSetup when it holds none).
    SetupBoard(const Identity& identity, const BoardSetup& stored, uint32_t saves);

    // ---- USB requests, in interrupt context.
    // GET_REPORT of type Feature: puts the report ID and the report into out (1 + 48 bytes at most)
    // and returns the length, or 0 to STALL.
    size_t get_report(uint8_t id, uint8_t* out, size_t capacity) const;
    // SET_REPORT of type Feature, at its setup stage: whether a data stage of this length is taken
    // for this report (false: STALL).
    bool accepts(uint8_t id, size_t length) const;
    // The data stage, report ID first: false if refused. One that does not start with the report ID
    // also sets INFO's result to BAD_REQUEST, since a driver may have ended the request already.
    bool set_report(uint8_t id, const uint8_t* data, size_t length);

    // ---- Main loop. Call write_done() with the USB interrupt masked.
    Action action() const { return action_; }
    const uint8_t* record() const { return record_; }  // Action::Write: SetupRecord::kSize bytes to store
    void write_done(bool ok);                           // after Action::Write

    const BoardSetup& stored() const { return stored_; }
    const BoardSetup& pending() const { return pending_; }
    uint32_t saves() const { return saves_; }
    uint8_t result() const { return result_; }

private:
    void command(uint8_t c);
    void start_write(const BoardSetup& setup);

    Identity   identity_;
    BoardSetup stored_;
    BoardSetup pending_;
    BoardSetup writing_;
    uint32_t   saves_ = 0;
    uint8_t    result_ = DS5E_SETUP_OK;
    Action     action_ = Action::None;
    uint8_t    record_[SetupRecord::kSize] = {};
};

}  // namespace ds5e
