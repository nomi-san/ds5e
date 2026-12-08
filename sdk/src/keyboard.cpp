// The keyboard as a controller. MIT License.
#include "ds5e/keyboard.hpp"

#include "ds5e/pad.hpp"

namespace ds5e {
namespace {

// USB HID keyboard usages (page 7), as SDL's scancodes number them.
enum Usage : uint16_t {
    A = 4, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Digit1 = 30, Digit2, Digit3, Digit4, Digit5, Digit6, Digit7, Digit8, Digit9, Digit0,
    Return = 40, Escape, Backspace, Tab, Space, Minus, Equals, LeftBracket, RightBracket, Backslash,
    Insert = 73, Home, PageUp, Delete, End, PageDown, Right, Left, Down, Up,
};

using PA = PadAction;

// chiaki-ng's defaults (gui/src/settings.cpp, Settings::GetControllerMapping), its Qt keys by position.
constexpr KeyBinding kChiaki[] = {
    {Return, PA::Cross},        {Backspace, PA::Circle},      {Backslash, PA::Square},
    {C, PA::Triangle},          {Left, PA::DpadLeft},         {Right, PA::DpadRight},
    {Up, PA::DpadUp},           {Down, PA::DpadDown},         {Digit2, PA::L1},
    {Digit3, PA::R1},           {Digit1, PA::L2},             {Digit4, PA::R2},
    {Digit5, PA::L3},           {Digit6, PA::R3},             {O, PA::Options},
    {F, PA::Create},            {T, PA::Touchpad},            {Escape, PA::PS},
    {RightBracket, PA::LeftRight}, {LeftBracket, PA::LeftLeft}, {Insert, PA::LeftUp},
    {Delete, PA::LeftDown},     {Equals, PA::RightRight},     {Minus, PA::RightLeft},
    {PageUp, PA::RightUp},      {PageDown, PA::RightDown},
};

// ePSXe's pad 1 defaults (its readme, "Player 1 - default"): Select is Create, Start is Options.
// The rest are ours: the left stick on T F G H, the right on I J K L, L3 Y, R3 U, PS Escape,
// touchpad Tab, mute M.
constexpr KeyBinding kEpsxe[] = {
    {Up, PA::DpadUp},     {Down, PA::DpadDown},   {Left, PA::DpadLeft},    {Right, PA::DpadRight},
    {D, PA::Triangle},    {S, PA::Square},        {X, PA::Circle},         {Z, PA::Cross},
    {W, PA::L1},          {Q, PA::L2},            {E, PA::R1},             {R, PA::R2},
    {V, PA::Options},     {C, PA::Create},
    {T, PA::LeftUp},      {G, PA::LeftDown},      {F, PA::LeftLeft},       {H, PA::LeftRight},
    {I, PA::RightUp},     {K, PA::RightDown},     {J, PA::RightLeft},      {L, PA::RightRight},
    {Y, PA::L3},          {U, PA::R3},            {Escape, PA::PS},        {Tab, PA::Touchpad},
    {M, PA::Mute},
};

constexpr KeyPreset kPresets[] = {
    {"chiaki", "chiaki-ng's defaults: Return Cross, Backspace Circle, \\ Square, C Triangle, arrows d-pad",
     kChiaki, sizeof kChiaki / sizeof kChiaki[0]},
    {"epsxe", "ePSXe's defaults: Z Cross, X Circle, S Square, D Triangle, Q W E R shoulders, arrows d-pad",
     kEpsxe, sizeof kEpsxe / sizeof kEpsxe[0]},
};

}  // namespace

const char* to_string(PadAction a)
{
    switch (a) {
    case PA::None: return "none";
    case PA::Cross: return "Cross";
    case PA::Circle: return "Circle";
    case PA::Square: return "Square";
    case PA::Triangle: return "Triangle";
    case PA::L1: return "L1";
    case PA::R1: return "R1";
    case PA::L2: return "L2";
    case PA::R2: return "R2";
    case PA::L3: return "L3";
    case PA::R3: return "R3";
    case PA::Create: return "Create";
    case PA::Options: return "Options";
    case PA::PS: return "PS";
    case PA::Touchpad: return "Touchpad";
    case PA::Mute: return "Mute";
    case PA::DpadUp: return "D-pad up";
    case PA::DpadDown: return "D-pad down";
    case PA::DpadLeft: return "D-pad left";
    case PA::DpadRight: return "D-pad right";
    case PA::LeftUp: return "left stick up";
    case PA::LeftDown: return "left stick down";
    case PA::LeftLeft: return "left stick left";
    case PA::LeftRight: return "left stick right";
    case PA::RightUp: return "right stick up";
    case PA::RightDown: return "right stick down";
    case PA::RightLeft: return "right stick left";
    case PA::RightRight: return "right stick right";
    case PA::Count: break;
    }
    return "?";
}

const KeyPreset* find_key_preset(std::string_view name)
{
    for (const KeyPreset& p : kPresets) {
        if (p.name == name) return &p;
    }
    return nullptr;
}

const KeyPreset* key_presets(size_t& count)
{
    count = sizeof kPresets / sizeof kPresets[0];
    return kPresets;
}

KeyboardPad::KeyboardPad(const KeyPreset& preset, uint32_t min_press_us)
    : preset_(preset), min_press_us_(min_press_us)
{
}

bool KeyboardPad::key(uint16_t usage, bool down, uint64_t now_us)
{
    bool bound = false;
    if (usage >= kUsages || down_[usage] == down) {
        // Out of range, or a repeat of what is already known.
        for (size_t i = 0; i < preset_.count; ++i) bound |= preset_.bindings[i].usage == usage;
        return bound;
    }
    down_[usage] = down;
    for (size_t i = 0; i < preset_.count; ++i) {
        const KeyBinding& b = preset_.bindings[i];
        if (b.usage != usage) continue;
        bound = true;
        ActionState& a = actions_[static_cast<size_t>(b.action)];
        if (down) {
            // A new press, unless a short one before it is still being held out.
            if (a.keys_down == 0 && now_us >= a.held_until) a.pressed_at = now_us;
            ++a.keys_down;
        } else if (a.keys_down > 0 && --a.keys_down == 0) {
            a.held_until = a.pressed_at + min_press_us_;
        }
    }
    return bound;
}

void KeyboardPad::release_all(uint64_t now_us)
{
    for (size_t usage = 0; usage < kUsages; ++usage) {
        if (down_[usage]) key(static_cast<uint16_t>(usage), false, now_us);
    }
}

bool KeyboardPad::active(PadAction action, uint64_t now_us) const
{
    const ActionState& a = actions_[static_cast<size_t>(action)];
    return a.keys_down > 0 || now_us < a.held_until;
}

std::optional<uint64_t> KeyboardPad::next_change(uint64_t now_us) const
{
    std::optional<uint64_t> soonest;
    for (const ActionState& a : actions_) {
        if (a.keys_down == 0 && a.held_until > now_us && (!soonest || a.held_until < *soonest)) soonest = a.held_until;
    }
    return soonest;
}

void KeyboardPad::apply(ds5e_state& s, uint64_t now_us) const
{
    static constexpr struct {
        PadAction action;
        uint32_t  button;
    } kButtons[] = {
        {PA::Cross, DS5E_BTN_CROSS},     {PA::Circle, DS5E_BTN_CIRCLE},     {PA::Square, DS5E_BTN_SQUARE},
        {PA::Triangle, DS5E_BTN_TRIANGLE}, {PA::L1, DS5E_BTN_L1},           {PA::R1, DS5E_BTN_R1},
        {PA::L3, DS5E_BTN_L3},           {PA::R3, DS5E_BTN_R3},             {PA::Create, DS5E_BTN_CREATE},
        {PA::Options, DS5E_BTN_OPTIONS}, {PA::PS, DS5E_BTN_PS},             {PA::Touchpad, DS5E_BTN_TOUCHPAD},
        {PA::Mute, DS5E_BTN_MUTE},
    };
    for (const auto& b : kButtons) {
        if (active(b.action, now_us)) s.buttons |= b.button;
    }
    if (active(PA::L2, now_us)) s.l2 = 255;
    if (active(PA::R2, now_us)) s.r2 = 255;

    const bool up = active(PA::DpadUp, now_us);
    const bool down = active(PA::DpadDown, now_us);
    const bool left = active(PA::DpadLeft, now_us);
    const bool right = active(PA::DpadRight, now_us);
    if (up || down || left || right) s.hat = hat_from_dpad(up, down, left, right);

    // A stick held by any of its keys is the keys' alone; opposite keys cancel to the centre.
    auto axis = [](bool low, bool high) -> uint8_t { return low == high ? 128 : low ? 0 : 255; };
    const bool lu = active(PA::LeftUp, now_us);
    const bool ld = active(PA::LeftDown, now_us);
    const bool ll = active(PA::LeftLeft, now_us);
    const bool lr = active(PA::LeftRight, now_us);
    if (lu || ld || ll || lr) {
        s.lx = axis(ll, lr);
        s.ly = axis(lu, ld);
    }
    const bool ru = active(PA::RightUp, now_us);
    const bool rd = active(PA::RightDown, now_us);
    const bool rl = active(PA::RightLeft, now_us);
    const bool rr = active(PA::RightRight, now_us);
    if (ru || rd || rl || rr) {
        s.rx = axis(rl, rr);
        s.ry = axis(ru, rd);
    }
}

}  // namespace ds5e
