// ds5e command-line tool. MIT License.
#include <ds5e/clock.hpp>
#include <ds5e/discover.hpp>
#include <ds5e/host.hpp>
#include <ds5e/net.hpp>
#include <ds5e/random.hpp>
#include <ds5e/sdk.hpp>
#include <ds5e/virtual_board.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

volatile std::sig_atomic_t stop_requested = 0;

void on_signal(int) { stop_requested = 1; }

void usage()
{
    std::puts(
        "usage: ds5e <command> [options]\n"
        "\n"
        "commands:\n"
        "  discover [--target ADDR] [--time MS]\n"
        "      list the boards that answer HELLO (default target 255.255.255.255:9555;\n"
        "      a subnet's broadcast address, or one board's, reaches further on Windows)\n"
        "  sim [--bind ADDR] (--key HEX | --dev) [--label TEXT] [--id HEX] [--demo-feedback]\n"
        "      run a virtual board until Ctrl+C (default bind 0.0.0.0:9555); --demo-feedback plays\n"
        "      the console's side: every 2 s the motors pulse and the lightbar and player LEDs change\n"
        "  monitor BOARD (--key HEX | --dev) [--seconds N]\n"
        "      open a session, hold the input neutral, and show link, status and feedback\n"
        "  pattern BOARD (--key HEX | --dev) [--seconds N]\n"
        "      send test input: the left stick circles once a second, the face buttons cycle\n"
        "\n"
        "  BOARD and ADDR are IPv4 addresses with an optional :port (default 9555).\n"
        "  HEX keys are 64 hex digits. --dev talks to a board in development mode (no key).\n"
        "  monitor and pattern take the board over from any other host.\n"
        "\n"
        "planned: setup (keys and addresses over USB), agent (gamepad and keyboard), bootloader\n"
        "\n"
        "  --version    print the tool and protocol versions");
}

// ---- Arguments --------------------------------------------------------------------------------

struct Args {
    std::vector<std::string_view> positional;
    std::vector<std::pair<std::string_view, std::string_view>> options;  // value "" for flags
    std::string error;

    std::optional<std::string_view> get(std::string_view name) const
    {
        for (const auto& o : options) {
            if (o.first == name) return o.second;
        }
        return std::nullopt;
    }
    bool has(std::string_view name) const { return get(name).has_value(); }
};

Args parse(int argc, char** argv, int first, const std::vector<std::string_view>& with_value)
{
    Args a;
    for (int i = first; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg.size() > 2 && arg.substr(0, 2) == "--") {
            bool takes_value = false;
            for (std::string_view v : with_value) takes_value |= v == arg;
            if (!takes_value) {
                a.options.emplace_back(arg, "");
            } else if (i + 1 < argc) {
                a.options.emplace_back(arg, argv[++i]);
            } else {
                a.error = std::string(arg) + " needs a value";
            }
        } else {
            a.positional.push_back(arg);
        }
    }
    return a;
}

// --key HEX or --dev; prints why not and returns false.
bool read_auth(const Args& a, uint8_t key[DS5E_KEY_SIZE], bool& development)
{
    development = a.has("--dev");
    const auto hex = a.get("--key");
    if (development == hex.has_value()) {
        std::fprintf(stderr, "give either --key HEX or --dev\n");
        return false;
    }
    if (hex && !ds5e::parse_key(*hex, key)) {
        std::fprintf(stderr, "--key wants 64 hex digits\n");
        return false;
    }
    return true;
}

std::optional<ds5e::Endpoint> read_endpoint(std::string_view text)
{
    const auto e = ds5e::parse_endpoint(text);
    if (!e) std::fprintf(stderr, "not an IPv4 address with an optional :port: %.*s\n", static_cast<int>(text.size()), text.data());
    return e;
}

// ---- Printing ---------------------------------------------------------------------------------

std::mutex print_lock;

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
    switch (s) {
    case DS5E_INPUT_NEUTRAL: return "neutral";
    case DS5E_INPUT_LIVE: return "live";
    case DS5E_INPUT_FAILSAFE: return "failsafe";
    }
    return "?";
}

const char* usb_state_name(uint8_t s)
{
    switch (s) {
    case DS5E_USB_DETACHED: return "detached";
    case DS5E_USB_ATTACHED: return "attached";
    case DS5E_USB_ADDRESSED: return "addressed";
    case DS5E_USB_CONFIGURED: return "configured";
    case DS5E_USB_SUSPENDED: return "suspended";
    }
    return "?";
}

const char* pad_state_name(uint8_t s)
{
    switch (s) {
    case DS5E_PAD_ABSENT: return "absent";
    case DS5E_PAD_STARTING: return "starting";
    case DS5E_PAD_READY: return "ready";
    case DS5E_PAD_ERROR: return "error";
    }
    return "?";
}

void print_input(const ds5e_state& s, uint8_t input_state)
{
    std::lock_guard<std::mutex> lock(print_lock);
    std::printf("input %-8s buttons %04lx  sticks %3u %3u %3u %3u  triggers %3u %3u  hat %u\n",
                input_state_name(input_state), static_cast<unsigned long>(s.buttons), s.lx, s.ly, s.rx, s.ry,
                s.l2, s.r2, s.hat);
}

// ---- Commands ---------------------------------------------------------------------------------

int run_discover(const Args& a)
{
    ds5e::Endpoint target{ds5e::kLimitedBroadcast, DS5E_DEFAULT_PORT};
    if (const auto t = a.get("--target")) {
        const auto e = read_endpoint(*t);
        if (!e) return 2;
        target = *e;
    }
    uint32_t time_ms = 500;
    if (const auto t = a.get("--time")) time_ms = static_cast<uint32_t>(std::strtoul(std::string(*t).c_str(), nullptr, 10));
    const std::vector<ds5e::Discovery::Found> found = ds5e::discover(target, time_ms);
    if (found.empty()) {
        std::printf("no board answered at %s within %u ms\n", ds5e::to_string(target).c_str(), time_ms);
        return 1;
    }
    for (const ds5e::Discovery::Found& f : found) {
        const ds5e_challenge& c = f.challenge;
        char label[DS5E_LABEL_SIZE + 1] = {};
        std::memcpy(label, c.label, DS5E_LABEL_SIZE);
        std::printf("%-21s  id %016llx  firmware %u.%u.%u  %s  %s%s%s  %s\n", ds5e::to_string(f.from).c_str(),
                    static_cast<unsigned long long>(c.board_id), (c.firmware_version >> 16) & 0xFF,
                    (c.firmware_version >> 8) & 0xFF, c.firmware_version & 0xFF,
                    c.auth_mode == DS5E_AUTH_HMAC_SHA256 ? "hmac" : "development",
                    c.flags & DS5E_BOARD_CONSOLE_CONNECTED ? "console " : "",
                    c.flags & DS5E_BOARD_PAD_READY ? "pad " : "",
                    c.flags & DS5E_BOARD_SESSION_ACTIVE ? "session " : "", label);
    }
    return 0;
}

int run_sim(const Args& a)
{
    ds5e::VirtualBoard::Options o;
    o.bind = ds5e::Endpoint{ds5e::kAnyAddress, DS5E_DEFAULT_PORT};
    if (const auto b = a.get("--bind")) {
        const auto e = read_endpoint(*b);
        if (!e) return 2;
        o.bind = *e;
    }
    if (!read_auth(a, o.key, o.development)) return 2;
    if (const auto id = a.get("--id")) {
        o.identity.board_id = std::strtoull(std::string(*id).c_str(), nullptr, 16);
    } else {
        ds5e::random_bytes(&o.identity.board_id, sizeof o.identity.board_id);
    }
    const ds5e::Version v = ds5e::sdk_version();
    o.identity.firmware_version = static_cast<uint32_t>(v.major << 16 | v.minor << 8 | v.patch);
    const std::string_view label = a.get("--label").value_or("virtual");
    std::memcpy(o.identity.label, label.data(), std::min<size_t>(label.size(), DS5E_LABEL_SIZE));
    o.on_session = [](uint32_t session, const ds5e::Endpoint& host) {
        std::lock_guard<std::mutex> lock(print_lock);
        if (session)
            std::printf("session %08lx opened by %s\n", static_cast<unsigned long>(session), ds5e::to_string(host).c_str());
        else
            std::printf("session ended\n");
    };

    ds5e::VirtualBoard board(o);
    std::printf("virtual board %016llx on %s, %s; Ctrl+C to stop\n",
                static_cast<unsigned long long>(o.identity.board_id), ds5e::to_string(board.local_endpoint()).c_str(),
                o.development ? "development mode" : "HMAC");
    // The input as the console reads it, printed at most ten times a second when what is printed
    // changed (motion alone changes all the time).
    auto shown_fields = [](const ds5e_state& s, uint8_t input_state) {
        return std::vector<uint32_t>{s.buttons, s.lx, s.ly, s.rx, s.ry, s.l2, s.r2, s.hat, input_state};
    };
    std::vector<uint32_t> shown;
    const bool demo = a.has("--demo-feedback");
    static constexpr uint8_t kColours[][3] = {{0xFF, 0x00, 0x00}, {0x00, 0xFF, 0x00}, {0x00, 0x40, 0xFF}};
    static constexpr uint8_t kPlayers[] = {0x04, 0x0A, 0x15, 0x1B};  // players 1 .. 4 on the five LEDs
    for (uint32_t tick = 0; !stop_requested; ++tick) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const ds5e_state now = board.input();
        const uint8_t now_state = board.input_state();
        const std::vector<uint32_t> fields = shown_fields(now, now_state);
        if (fields != shown) {
            print_input(now, now_state);
            shown = fields;
        }
        if (demo && (tick % 20 == 0 || tick % 20 == 4)) {
            // A USB output report as the console sends it: motors on for 400 ms, then off.
            uint8_t report[DS5E_OUTPUT_REPORT_SIZE] = {0x02};
            const bool pulse = tick % 20 == 0;
            report[1] = 0x01 | 0x02;  // compatible vibration, haptics select
            report[3] = pulse ? 0x40 : 0;  // right motor
            report[4] = pulse ? 0xC0 : 0;  // left motor
            if (pulse) {
                const uint8_t* c = kColours[(tick / 20) % 3];
                report[2] = 0x04 | 0x10;  // lightbar, player LEDs
                report[44] = kPlayers[(tick / 20) % 4];
                report[45] = c[0];
                report[46] = c[1];
                report[47] = c[2];
            }
            board.set_output_report(report, sizeof report);
        }
    }
    const ds5e::VirtualBoard::Stats s = board.stats();
    std::printf("received %llu datagrams (%llu STATE), sent %llu\n", static_cast<unsigned long long>(s.received),
                static_cast<unsigned long long>(s.states), static_cast<unsigned long long>(s.sent));
    return 0;
}

// Shared by monitor and pattern: events printed, STATUS once a second, FEEDBACK on change.
ds5e::Host::Options printing_options()
{
    ds5e::Host::Options o;
    o.on_event = [last_status = uint32_t{0}, have_status = false, last_report = std::vector<uint8_t>()](
                     const ds5e::Host::Event& e) mutable {
        std::lock_guard<std::mutex> lock(print_lock);
        switch (e.event.kind) {
        case ds5e::HostSession::Event::Kind::Link:
            std::printf("link %s\n", link_name(e.event.link));
            break;
        case ds5e::HostSession::Event::Kind::Status: {
            if (have_status && e.event.at_us - last_status < 1000000) break;
            have_status = true;
            last_status = e.event.at_us;
            const ds5e_status& s = e.event.status;
            char rx_to_usb[16];
            if (s.rx_to_usb_us == DS5E_RX_TO_USB_PENDING)
                std::snprintf(rx_to_usb, sizeof rx_to_usb, "pending");
            else
                std::snprintf(rx_to_usb, sizeof rx_to_usb, "%u us", static_cast<unsigned>(s.rx_to_usb_us));
            // How old the newest STATE the board applied was when this STATUS arrived.
            char age[24];
            if (s.state_seq == 0)
                std::snprintf(age, sizeof age, "none yet");
            else
                std::snprintf(age, sizeof age, "%ld us",
                              static_cast<long>(static_cast<int32_t>(e.event.at_us - s.state_host_time_us)));
            std::printf("status input %s, usb %s, pad %s, poll %u us, rx->usb %s, STATE %lu accepted, "
                        "%lu dropped, newest STATE's age %s\n",
                        input_state_name(s.input_state), usb_state_name(s.usb_state), pad_state_name(s.pad_state),
                        static_cast<unsigned>(s.poll_interval_us), rx_to_usb,
                        static_cast<unsigned long>(s.rx_accepted), static_cast<unsigned long>(s.rx_dropped), age);
            break;
        }
        case ds5e::HostSession::Event::Kind::Feedback: {
            const ds5e_feedback& f = e.event.feedback;
            const std::vector<uint8_t> report(f.output_report, f.output_report + f.report_length);
            if (report == last_report) break;
            last_report = report;
            std::printf("feedback output report %u bytes:", static_cast<unsigned>(f.report_length));
            for (size_t i = 0; i < report.size() && i < 16; ++i) std::printf(" %02x", report[i]);
            std::printf("%s, haptics %u %u\n", report.size() > 16 ? " ..." : "", f.haptic_left, f.haptic_right);
            break;
        }
        }
    };
    return o;
}

std::optional<ds5e::Host::BoardConfig> board_config(const Args& a)
{
    if (a.positional.size() != 1) {
        std::fprintf(stderr, "name one BOARD\n");
        return std::nullopt;
    }
    ds5e::Host::BoardConfig c;
    const auto e = read_endpoint(a.positional[0]);
    if (!e || !read_auth(a, c.key, c.development)) return std::nullopt;
    c.address = *e;
    return c;
}

double seconds_option(const Args& a, double fallback)
{
    const auto s = a.get("--seconds");
    return s ? std::strtod(std::string(*s).c_str(), nullptr) : fallback;
}

int run_monitor(const Args& a)
{
    const auto config = board_config(a);
    if (!config) return 2;
    const double seconds = seconds_option(a, 1e9);
    ds5e::Host host(printing_options());
    std::printf("monitoring %s from %s; Ctrl+C to stop\n", ds5e::to_string(config->address).c_str(),
                ds5e::to_string(host.local_endpoint()).c_str());
    const ds5e::Host::BoardId id = host.add_board(*config);
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (!stop_requested && std::chrono::steady_clock::now() < end)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    (void)id;
    return 0;
}

int run_pattern(const Args& a)
{
    const auto config = board_config(a);
    if (!config) return 2;
    const double seconds = seconds_option(a, 10);
    ds5e::Host host(printing_options());
    const ds5e::Host::BoardId id = host.add_board(*config);
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (host.link(id) != ds5e::HostSession::Link::Live) {
        if (stop_requested || std::chrono::steady_clock::now() > give_up) {
            std::fprintf(stderr, "no session with %s\n", ds5e::to_string(config->address).c_str());
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    constexpr double kTau = 6.283185307179586;
    constexpr uint32_t kButtons[] = {DS5E_BTN_CROSS, DS5E_BTN_CIRCLE, DS5E_BTN_SQUARE, DS5E_BTN_TRIANGLE};
    const auto start = std::chrono::steady_clock::now();
    auto next = start;
    while (!stop_requested) {
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (t >= seconds) break;
        ds5e_state s;
        ds5e_state_set_neutral(&s);
        s.lx = static_cast<uint8_t>(std::lround(127.5 + 127.5 * std::cos(kTau * t)));
        s.ly = static_cast<uint8_t>(std::lround(127.5 + 127.5 * std::sin(kTau * t)));
        s.buttons = kButtons[static_cast<size_t>(t * 2) % 4];
        host.set_state(id, s);
        next += std::chrono::milliseconds(4);  // the console reads every 4 ms
        std::this_thread::sleep_until(next);
    }
    ds5e_state neutral;
    ds5e_state_set_neutral(&neutral);
    host.set_state(id, neutral);
    const ds5e::Host::Stats st = host.stats();
    std::printf("sent %llu datagrams\n", static_cast<unsigned long long>(st.sent));
    return 0;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        usage();
        return 0;
    }
    // Unbuffered: the commands report as they go, into a file or a pipe as well.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string_view command = argv[1];
    if (command == "--version") {
        const ds5e::Version v = ds5e::sdk_version();
        std::printf("ds5e %d.%d.%d, protocol v%u\n", v.major, v.minor, v.patch, ds5e::protocol_version);
        return 0;
    }
    std::signal(SIGINT, on_signal);
    const Args a = parse(argc, argv, 2, {"--target", "--time", "--bind", "--key", "--label", "--id", "--seconds"});
    if (!a.error.empty()) {
        std::fprintf(stderr, "%s\n", a.error.c_str());
        return 2;
    }
    try {
        if (command == "discover") return run_discover(a);
        if (command == "sim") return run_sim(a);
        if (command == "monitor") return run_monitor(a);
        if (command == "pattern") return run_pattern(a);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "ds5e %.*s: %s\n", static_cast<int>(command.size()), command.data(), e.what());
        return 1;
    }
    usage();
    return 2;
}
