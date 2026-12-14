// ds5e-agent: a gamepad and the keyboard on this computer drive a ds5e board. MIT License.
//
// SDL3 reads the pad (a DualSense, a DualShock 4, an Xbox pad, anything SDL maps) and, while the
// agent's window has the focus, the keyboard through a preset. The state goes to the board the
// moment it changes; the console's rumble and lightbar come back to the pad.
#include <SDL3/SDL.h>

#include <ds5e/clock.hpp>
#include <ds5e/host.hpp>
#include <ds5e/keyboard.hpp>
#include <ds5e/net.hpp>
#include <ds5e/output_report.hpp>
#include <ds5e/pad.hpp>
#include <ds5e/sdk.hpp>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct Options {
    ds5e::Host::BoardConfig board;
    int                     pad_index = -1;  // -1: the first pad there is
    const ds5e::KeyPreset*  keys = nullptr;  // null: no keyboard
    float                   deadzone = 0;
    bool                    motion = true;
    bool                    window = true;
    bool                    verbose = false;
};

void usage()
{
    std::puts(
        "usage: ds5e-agent BOARD (--key HEX | --dev) [options]\n"
        "\n"
        "  BOARD            the board's IPv4 address, with an optional :port (default 9555)\n"
        "  --key HEX        the board's key, 64 hex digits\n"
        "  --dev            a board in development mode (no key)\n"
        "  --pad N          the Nth gamepad SDL lists (from 0); default: the first there is\n"
        "  --keys PRESET    the keyboard while the window has the focus: chiaki (default), epsxe, none\n"
        "  --deadzone PCT   a radial stick deadzone in percent, for a worn stick (default 0: games apply\n"
        "                   their own)\n"
        "  --no-motion      do not pass the pad's gyro and accelerometer on\n"
        "  --no-window      no window and so no keyboard: the pad alone, until Ctrl+C\n"
        "  --verbose        print what the window shows: the board's status once a second and what\n"
        "                   the console sends to the pad as it changes\n"
        "  --list-pads      print the gamepads SDL sees and exit\n"
        "  --list-keys      print the keyboard presets and exit");
}

void list_keys()
{
    size_t count = 0;
    const ds5e::KeyPreset* presets = ds5e::key_presets(count);
    for (size_t p = 0; p < count; ++p) {
        std::printf("%.*s: %.*s\n", static_cast<int>(presets[p].name.size()), presets[p].name.data(),
                    static_cast<int>(presets[p].description.size()), presets[p].description.data());
        for (size_t i = 0; i < presets[p].count; ++i) {
            const ds5e::KeyBinding& b = presets[p].bindings[i];
            std::printf("  %-14s %s\n", SDL_GetScancodeName(static_cast<SDL_Scancode>(b.usage)), ds5e::to_string(b.action));
        }
    }
}

const char* type_name(SDL_GamepadType type)
{
    switch (type) {
    case SDL_GAMEPAD_TYPE_PS5: return "DualSense";
    case SDL_GAMEPAD_TYPE_PS4: return "DualShock 4";
    case SDL_GAMEPAD_TYPE_PS3: return "DualShock 3";
    case SDL_GAMEPAD_TYPE_XBOX360: return "Xbox 360";
    case SDL_GAMEPAD_TYPE_XBOXONE: return "Xbox One/Series";
    default: return "other";
    }
}

int list_pads()
{
    if (!SDL_Init(SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (count == 0) std::puts("no gamepads");
    for (int i = 0; i < count; ++i) {
        const char* name = SDL_GetGamepadNameForID(ids[i]);
        std::printf("%d: %s (%s)\n", i, name ? name : "gamepad", type_name(SDL_GetGamepadTypeForID(ids[i])));
    }
    SDL_free(ids);
    SDL_Quit();
    return 0;
}

std::optional<Options> parse(int argc, char** argv)
{
    Options o;
    o.keys = ds5e::find_key_preset("chiaki");
    bool have_board = false;
    bool have_auth = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        auto value = [&]() -> std::optional<std::string_view> {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%.*s needs a value\n", static_cast<int>(a.size()), a.data());
                return std::nullopt;
            }
            return std::string_view(argv[++i]);
        };
        if (a == "--key") {
            const auto v = value();
            if (!v || !ds5e::parse_key(*v, o.board.key)) {
                std::fprintf(stderr, "--key wants 64 hex digits\n");
                return std::nullopt;
            }
            have_auth = true;
        } else if (a == "--dev") {
            o.board.development = true;
            have_auth = true;
        } else if (a == "--pad") {
            const auto v = value();
            if (!v) return std::nullopt;
            o.pad_index = std::atoi(std::string(*v).c_str());
        } else if (a == "--keys") {
            const auto v = value();
            if (!v) return std::nullopt;
            if (*v == "none") {
                o.keys = nullptr;
            } else if (!(o.keys = ds5e::find_key_preset(*v))) {
                std::fprintf(stderr, "no keyboard preset %.*s (--list-keys)\n", static_cast<int>(v->size()), v->data());
                return std::nullopt;
            }
        } else if (a == "--deadzone") {
            const auto v = value();
            if (!v) return std::nullopt;
            o.deadzone = static_cast<float>(std::atof(std::string(*v).c_str())) / 100.0f;
        } else if (a == "--no-motion") {
            o.motion = false;
        } else if (a == "--no-window") {
            o.window = false;
        } else if (a == "--verbose") {
            o.verbose = true;
        } else if (a.substr(0, 2) == "--") {
            std::fprintf(stderr, "unknown option %.*s\n", static_cast<int>(a.size()), a.data());
            return std::nullopt;
        } else {
            const auto e = ds5e::parse_endpoint(a);
            if (!e || have_board) {
                std::fprintf(stderr, "name one BOARD as an IPv4 address with an optional :port\n");
                return std::nullopt;
            }
            o.board.address = *e;
            have_board = true;
        }
    }
    if (!have_board || !have_auth) {
        usage();
        return std::nullopt;
    }
    if (!o.window) o.keys = nullptr;
    return o;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
std::string format(const char* f, ...)
{
    char text[160];
    va_list args;
    va_start(args, f);
    std::vsnprintf(text, sizeof text, f, args);
    va_end(args);
    return text;
}

// ---- The pad ----------------------------------------------------------------------------------

struct Pad {
    SDL_Gamepad*      gamepad = nullptr;
    SDL_JoystickID    id = 0;
    ds5e::PadMapping  mapping;
    bool              motion = false;
    std::string       name;
    // What it shows of the console's output report, so that it is not sent again.
    bool              lightbar_shown = false;
    uint8_t           rgb[3] = {};
    int               player = 0;
};

ds5e::PadMapping::Misc1 misc1_of(SDL_GamepadType type)
{
    // A DualSense's extra button is its mute; on an Xbox Series pad it is Share, which the spec
    // makes a touchpad click.
    switch (type) {
    case SDL_GAMEPAD_TYPE_PS5: return ds5e::PadMapping::Misc1::Mute;
    case SDL_GAMEPAD_TYPE_PS4: return ds5e::PadMapping::Misc1::Nothing;
    default: return ds5e::PadMapping::Misc1::Touchpad;
    }
}

void open_pad(Pad& pad, const Options& o)
{
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (!ids) return;
    const int pick = o.pad_index < 0 ? 0 : o.pad_index;
    if (pick < count) {
        pad.gamepad = SDL_OpenGamepad(ids[pick]);
        pad.id = ids[pick];
    }
    SDL_free(ids);
    if (!pad.gamepad) return;
    pad.mapping.misc1 = misc1_of(SDL_GetGamepadType(pad.gamepad));
    pad.mapping.stick_deadzone = o.deadzone;
    pad.mapping.motion = o.motion;
    pad.motion = o.motion && SDL_GamepadHasSensor(pad.gamepad, SDL_SENSOR_GYRO)
                 && SDL_GamepadHasSensor(pad.gamepad, SDL_SENSOR_ACCEL)
                 && SDL_SetGamepadSensorEnabled(pad.gamepad, SDL_SENSOR_GYRO, true)
                 && SDL_SetGamepadSensorEnabled(pad.gamepad, SDL_SENSOR_ACCEL, true);
    const char* name = SDL_GetGamepadName(pad.gamepad);
    pad.name = name ? name : "gamepad";
    const SDL_PropertiesID props = SDL_GetGamepadProperties(pad.gamepad);
    std::string with;
    auto add = [&with](bool has, const char* what) {
        if (has) with += (with.empty() ? " with " : ", ") + std::string(what);
    };
    add(pad.motion, "motion");
    add(SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false), "rumble");
    add(SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false), "lightbar");
    add(SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_PLAYER_LED_BOOLEAN, false), "player LEDs");
    std::printf("pad: %s (%s)%s\n", pad.name.c_str(), type_name(SDL_GetGamepadType(pad.gamepad)), with.c_str());
}

void close_pad(Pad& pad)
{
    if (pad.gamepad) SDL_CloseGamepad(pad.gamepad);
    pad = Pad();
}

// Shows on the pad what the console asks for: rumble, the lightbar's colour, the player.
void show_feedback(Pad& pad, const ds5e::DualSenseOutput& output, const ds5e::Rumble& rumble)
{
    if (!pad.gamepad) return;
    // Held a little past the next FEEDBACK (one a second at least), so a lost board stops it.
    SDL_RumbleGamepad(pad.gamepad, rumble.low, rumble.high, 1500);
    const uint8_t rgb[3] = {output.red, output.green, output.blue};
    if (output.lightbar_set && (!pad.lightbar_shown || std::memcmp(rgb, pad.rgb, 3) != 0)) {
        SDL_SetGamepadLED(pad.gamepad, rgb[0], rgb[1], rgb[2]);
        std::memcpy(pad.rgb, rgb, 3);
        pad.lightbar_shown = true;
    }
    const int player = output.player_leds_set ? ds5e::player_number(output.player_leds) : 0;
    if (player != 0 && player != pad.player) {
        SDL_SetGamepadPlayerIndex(pad.gamepad, player - 1);
        pad.player = player;
    }
}

ds5e::PadReading read_pad(const Pad& pad)
{
    using R = ds5e::PadReading;
    static constexpr struct {
        SDL_GamepadButton button;
        uint32_t          bit;
    } kButtons[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, R::South},
        {SDL_GAMEPAD_BUTTON_EAST, R::East},
        {SDL_GAMEPAD_BUTTON_WEST, R::West},
        {SDL_GAMEPAD_BUTTON_NORTH, R::North},
        {SDL_GAMEPAD_BUTTON_BACK, R::Back},
        {SDL_GAMEPAD_BUTTON_GUIDE, R::Guide},
        {SDL_GAMEPAD_BUTTON_START, R::Start},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, R::LeftStick},
        {SDL_GAMEPAD_BUTTON_RIGHT_STICK, R::RightStick},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, R::LeftShoulder},
        {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, R::RightShoulder},
        {SDL_GAMEPAD_BUTTON_DPAD_UP, R::DpadUp},
        {SDL_GAMEPAD_BUTTON_DPAD_DOWN, R::DpadDown},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, R::DpadLeft},
        {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, R::DpadRight},
        {SDL_GAMEPAD_BUTTON_MISC1, R::Misc1},
        {SDL_GAMEPAD_BUTTON_TOUCHPAD, R::Touchpad},
    };
    R r;
    SDL_Gamepad* g = pad.gamepad;
    for (const auto& b : kButtons) {
        if (SDL_GetGamepadButton(g, b.button)) r.buttons |= b.bit;
    }
    r.left_x = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX);
    r.left_y = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY);
    r.right_x = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTX);
    r.right_y = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTY);
    r.left_trigger = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
    r.right_trigger = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
    if (SDL_GetNumGamepadTouchpads(g) > 0) {
        const int fingers = SDL_GetNumGamepadTouchpadFingers(g, 0);
        for (int f = 0; f < fingers && f < 2; ++f) {
            bool down = false;
            float x = 0;
            float y = 0;
            float pressure = 0;
            if (SDL_GetGamepadTouchpadFinger(g, 0, f, &down, &x, &y, &pressure)) r.touch[f] = {down, x, y};
        }
    }
    if (pad.motion) {
        r.has_motion = SDL_GetGamepadSensorData(g, SDL_SENSOR_GYRO, r.gyro, 3)
                       && SDL_GetGamepadSensorData(g, SDL_SENSOR_ACCEL, r.accel, 3);
    }
    return r;
}

// ---- What the board says ----------------------------------------------------------------------

// Written on the Host's I/O thread, read on the main one.
struct FromBoard {
    std::mutex              mutex;
    ds5e::HostSession::Link link = ds5e::HostSession::Link::Idle;
    bool                    link_changed = false;
    bool                    have_status = false;
    ds5e_status             status{};
    bool                    feedback_new = false;
    ds5e_feedback           feedback{};
};

Uint32 wake_event = 0;

const char* link_name(ds5e::HostSession::Link link)
{
    switch (link) {
    case ds5e::HostSession::Link::Idle: return "idle";
    case ds5e::HostSession::Link::Handshaking: return "handshaking";
    case ds5e::HostSession::Link::Live: return "live";
    case ds5e::HostSession::Link::Unreachable: return "unreachable";
    }
    return "?";
}

const char* input_state_name(uint8_t s)
{
    return s == DS5E_INPUT_LIVE ? "live" : s == DS5E_INPUT_FAILSAFE ? "failsafe" : "neutral";
}

std::string usb_delay(uint16_t us)
{
    if (us == DS5E_RX_TO_USB_PENDING) return "pending";
    return format("%u us", static_cast<unsigned>(us));
}

const char* mute_led_name(uint8_t m)
{
    return m == 0 ? "off" : m == 1 ? "on" : "pulsing";
}

// ---- The window -------------------------------------------------------------------------------

struct Screen {
    SDL_Window*   window = nullptr;
    SDL_Renderer* renderer = nullptr;
    uint64_t      next_draw_us = 0;
};

void draw(Screen& screen, const std::vector<std::string>& lines)
{
    SDL_Renderer* r = screen.renderer;
    SDL_SetRenderScale(r, 1, 1);
    SDL_SetRenderDrawColor(r, 18, 20, 28, 255);
    SDL_RenderClear(r);
    SDL_SetRenderScale(r, 2, 2);
    SDL_SetRenderDrawColor(r, 225, 228, 236, 255);
    float y = 8;
    for (const std::string& line : lines) {
        SDL_RenderDebugText(r, 8, y, line.c_str());
        y += 12;
    }
    SDL_RenderPresent(r);
}

}  // namespace

int main(int argc, char** argv)
{
    // Unbuffered: what it reports reaches a file or a pipe at once.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--list-pads") == 0) return list_pads();
        if (std::strcmp(argv[i], "--list-keys") == 0) {
            list_keys();
            return 0;
        }
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        }
    }
    const std::optional<Options> parsed = parse(argc, argv);
    if (!parsed) return 2;
    const Options& o = *parsed;

    // The pad is read while another window has the focus: playing, that is the console's picture.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_Init(SDL_INIT_GAMEPAD | (o.window ? SDL_INIT_VIDEO : 0u))) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    wake_event = SDL_RegisterEvents(1);

    FromBoard from_board;
    std::unique_ptr<ds5e::Host> host;
    ds5e::Host::BoardId board = 0;
    try {
        ds5e::Host::Options ho;
        ho.on_event = [&from_board](const ds5e::Host::Event& e) {
            {
                std::lock_guard<std::mutex> lock(from_board.mutex);
                switch (e.event.kind) {
                case ds5e::HostSession::Event::Kind::Link:
                    from_board.link = e.event.link;
                    from_board.link_changed = true;
                    break;
                case ds5e::HostSession::Event::Kind::Status:
                    from_board.status = e.event.status;
                    from_board.have_status = true;
                    break;
                case ds5e::HostSession::Event::Kind::Feedback:
                    from_board.feedback = e.event.feedback;
                    from_board.feedback_new = true;
                    break;
                }
            }
            SDL_Event wake{};
            wake.type = wake_event;
            SDL_PushEvent(&wake);
        };
        host = std::make_unique<ds5e::Host>(ho);
        board = host->add_board(o.board);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "network: %s\n", e.what());
        SDL_Quit();
        return 1;
    }
    std::printf("board %s, %s; keyboard %s\n", ds5e::to_string(o.board.address).c_str(),
                o.board.development ? "development mode" : "HMAC",
                o.keys ? std::string(o.keys->name).c_str() : "off");

    Screen screen;
    if (o.window
        && !SDL_CreateWindowAndRenderer("ds5e agent", 800, 300, SDL_WINDOW_RESIZABLE, &screen.window, &screen.renderer)) {
        std::fprintf(stderr, "SDL window: %s\n", SDL_GetError());
        host.reset();
        SDL_Quit();
        return 1;
    }

    std::optional<ds5e::KeyboardPad> keyboard;
    if (o.keys) keyboard.emplace(*o.keys);
    Pad pad;
    open_pad(pad, o);
    if (!pad.gamepad) std::printf("pad: none at index %d yet (--list-pads)\n", o.pad_index < 0 ? 0 : o.pad_index);

    ds5e::DualSenseOutput output;
    bool have_feedback = false;
    ds5e::Rumble rumble;
    std::string feedback_printed;
    uint64_t status_printed_us = 0;
    ds5e::HostSession::Link link = ds5e::HostSession::Link::Idle;
    ds5e_status status{};
    bool have_status = false;
    ds5e_state state;
    ds5e_state_set_neutral(&state);

    bool running = true;
    while (running) {
        // Wait for an event, the next redraw, or the end of a short key press's hold.
        uint64_t now = ds5e::monotonic_us();
        uint64_t wake_at = o.window ? screen.next_draw_us : now + 1000000;
        if (keyboard) {
            if (const auto change = keyboard->next_change(now)) wake_at = *change < wake_at ? *change : wake_at;
        }
        const int32_t timeout_ms = wake_at <= now ? 0 : static_cast<int32_t>((wake_at - now + 999) / 1000);
        SDL_Event ev;
        bool have = SDL_WaitEventTimeout(&ev, timeout_ms);
        while (have) {
            now = ds5e::monotonic_us();
            switch (ev.type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                running = false;
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                if (!pad.gamepad) {
                    open_pad(pad, o);
                    if (have_feedback) show_feedback(pad, output, rumble);
                }
                break;
            case SDL_EVENT_GAMEPAD_REMOVED:
                if (pad.gamepad && ev.gdevice.which == pad.id) {
                    std::printf("pad: %s gone\n", pad.name.c_str());
                    close_pad(pad);
                    open_pad(pad, o);
                    if (have_feedback) show_feedback(pad, output, rumble);
                }
                break;
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
                if (keyboard && !ev.key.repeat) keyboard->key(static_cast<uint16_t>(ev.key.scancode), ev.key.down, now);
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                if (keyboard) keyboard->release_all(now);
                break;
            default:
                break;
            }
            have = SDL_PollEvent(&ev);
        }

        // The state as it stands, sent when it changed (the Host compares).
        now = ds5e::monotonic_us();
        if (pad.gamepad) {
            state = ds5e::map_pad(read_pad(pad), pad.mapping);
        } else {
            ds5e_state_set_neutral(&state);
        }
        if (keyboard) keyboard->apply(state, now);
        host->set_state(board, state);

        // What the board sent back.
        bool feedback_new = false;
        ds5e_feedback feedback{};
        bool link_changed = false;
        {
            std::lock_guard<std::mutex> lock(from_board.mutex);
            if (from_board.link_changed) {
                link = from_board.link;
                link_changed = true;
                from_board.link_changed = false;
            }
            if (from_board.have_status) {
                status = from_board.status;
                have_status = true;
            }
            if (from_board.feedback_new) {
                feedback = from_board.feedback;
                feedback_new = true;
                from_board.feedback_new = false;
            }
        }
        if (link_changed) {
            std::printf("link %s\n", link_name(link));
            if (link != ds5e::HostSession::Link::Live && pad.gamepad) {
                rumble = ds5e::Rumble();
                SDL_RumbleGamepad(pad.gamepad, 0, 0, 0);
            }
        }
        if (feedback_new) {
            // Each FEEDBACK holds all the console has set; empty after a USB reset (rumble stops).
            output = ds5e::DualSenseOutput::from_feedback(feedback);
            rumble = ds5e::rumble_for(output, feedback.haptic_left, feedback.haptic_right);
            have_feedback = true;
            show_feedback(pad, output, rumble);
            if (o.verbose) {
                const std::string line = format(
                    "feedback: rumble %04x %04x, lightbar %s, player %d, mute LED %s", rumble.low, rumble.high,
                    output.lightbar_set ? format("%02x %02x %02x", output.red, output.green, output.blue).c_str() : "-",
                    output.player_leds_set ? ds5e::player_number(output.player_leds) : 0,
                    output.mute_led_set ? mute_led_name(output.mute_led) : "-");
                if (line != feedback_printed) {
                    std::printf("%s\n", line.c_str());
                    feedback_printed = line;
                }
            }
        }
        if (o.verbose && have_status && now >= status_printed_us + 1000000) {
            status_printed_us = now;
            std::printf("status: input %s, pad %s, rx->usb %s, STATE %lu accepted, %lu dropped\n",
                        input_state_name(status.input_state), status.pad_state == DS5E_PAD_READY ? "ready" : "not ready",
                        usb_delay(status.rx_to_usb_us).c_str(),
                        static_cast<unsigned long>(status.rx_accepted), static_cast<unsigned long>(status.rx_dropped));
        }

        if (o.window && now >= screen.next_draw_us) {
            screen.next_draw_us = now + 100000;
            std::vector<std::string> lines;
            lines.push_back(format("board  %s  %s", ds5e::to_string(o.board.address).c_str(), link_name(link)));
            lines.push_back(format("pad    %.36s", pad.gamepad ? pad.name.c_str() : "none"));
            lines.push_back(format("keys   %s", keyboard ? std::string(keyboard->preset().name).c_str() : "off"));
            lines.push_back(format("input  buttons %04lx  hat %u  L2 %3u  R2 %3u", static_cast<unsigned long>(state.buttons),
                                   state.hat, state.l2, state.r2));
            lines.push_back(format("       L %3u %3u  R %3u %3u  touch %s  motion %s", state.lx, state.ly, state.rx,
                                   state.ry, state.flags & (DS5E_STATE_TOUCH0_ACTIVE | DS5E_STATE_TOUCH1_ACTIVE) ? "on" : "-",
                                   (state.flags & DS5E_STATE_IMU_MASK) ? "on" : "-"));
            if (have_status) {
                lines.push_back(format("board  input %s, pad %s, rx->usb %s", input_state_name(status.input_state),
                                       status.pad_state == DS5E_PAD_READY ? "ready" : "not ready",
                                       usb_delay(status.rx_to_usb_us).c_str()));
                lines.push_back(format("       STATE %lu accepted, %lu dropped", static_cast<unsigned long>(status.rx_accepted),
                                       static_cast<unsigned long>(status.rx_dropped)));
            }
            lines.push_back(format("rumble %04x %04x  lightbar %02x %02x %02x  player %d", rumble.low, rumble.high,
                                   output.red, output.green, output.blue,
                                   output.player_leds_set ? ds5e::player_number(output.player_leds) : 0));
            draw(screen, lines);
        }
    }

    // Neutral first, then CLOSE as the Host goes, before SDL does: its events are pushed into SDL.
    ds5e_state_set_neutral(&state);
    host->set_state(board, state);
    host.reset();
    if (pad.gamepad) SDL_RumbleGamepad(pad.gamepad, 0, 0, 0);
    close_pad(pad);
    if (screen.renderer) SDL_DestroyRenderer(screen.renderer);
    if (screen.window) SDL_DestroyWindow(screen.window);
    SDL_Quit();
    return 0;
}
