// The keyboard as a controller: presets, and the state the held keys make (spec §13). MIT License.
//
// A key is its USB HID usage on the keyboard page, which is also SDL's scancode: a position on the
// keyboard rather than the letter printed on it, so a preset works the same on every layout.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "ds5e/protocol.h"

namespace ds5e {

enum class PadAction : uint8_t {
    None,
    Cross, Circle, Square, Triangle,
    L1, R1, L2, R2, L3, R3,
    Create, Options, PS, Touchpad, Mute,
    DpadUp, DpadDown, DpadLeft, DpadRight,
    LeftUp, LeftDown, LeftLeft, LeftRight,
    RightUp, RightDown, RightLeft, RightRight,
    Count,
};

const char* to_string(PadAction action);

struct KeyBinding {
    uint16_t  usage;  // USB HID keyboard usage = SDL_Scancode
    PadAction action;
};

struct KeyPreset {
    std::string_view  name;
    std::string_view  description;
    const KeyBinding* bindings;
    size_t            count;
};

// "chiaki": chiaki-ng's own defaults. "epsxe": ePSXe's pad 1 defaults, with what a PS5 pad has and a
// PlayStation pad did not (sticks, L3, R3, PS, touchpad, mute) on keys ePSXe leaves free.
const KeyPreset* find_key_preset(std::string_view name);
const KeyPreset* key_presets(size_t& count);

// The held keys as controller input. Digital keys give full deflection and full trigger travel.
// A press shorter than `min_press_us` is held until then: a press and its release inside one of
// the console's 4 ms reads would be lost, and the PS5's menus have ignored taps shorter than
// tens of milliseconds.
class KeyboardPad {
public:
    static constexpr uint32_t kMinPressUs = 60000;

    explicit KeyboardPad(const KeyPreset& preset, uint32_t min_press_us = kMinPressUs);

    // A key went down or up (key repeats are not presses). False when the preset does not bind it.
    bool key(uint16_t usage, bool down, uint64_t now_us);
    // Every key let go at once, as when the window loses the keyboard.
    void release_all(uint64_t now_us);

    // The keys over `state`: their buttons added, their d-pad, sticks and triggers in place of
    // the state's own while any is held.
    void apply(ds5e_state& state, uint64_t now_us) const;
    // When a released key's minimum hold runs out after now_us, if any is pending.
    std::optional<uint64_t> next_change(uint64_t now_us) const;

    const KeyPreset& preset() const { return preset_; }

private:
    static constexpr size_t kActions = static_cast<size_t>(PadAction::Count);
    static constexpr size_t kUsages = 256;

    struct ActionState {
        uint8_t  keys_down = 0;
        uint64_t pressed_at = 0;
        uint64_t held_until = 0;  // the minimum hold's end after the last key let go
    };

    bool active(PadAction action, uint64_t now_us) const;

    const KeyPreset& preset_;
    uint32_t         min_press_us_;
    bool             down_[kUsages] = {};
    ActionState      actions_[kActions] = {};
};

}  // namespace ds5e
