// Host link: board side of the ds5e input protocol (UDP 9555) via ds5e::BoardSession. MIT License.
#include "host_link.h"

#include <ds5e/board_session.hpp>
#include <new>
#include <string.h>

#include "auth_pad.h"
#include "board_pins.h"
#include "console.h"
#include "ds5_mirror.h"
#include "entropy.h"
#include "hardware/gpio.h"
#include "identity.h"
#include "usb_device.h"

namespace host_link {
namespace {

constexpr uint32_t kHapticsEveryUs = 10'000u;
constexpr uint32_t kDropLogUs = 1'000'000u;

alignas(ds5e::BoardSession) uint8_t session_storage[sizeof(ds5e::BoardSession)];
ds5e::BoardSession* session = nullptr;
bool                development = false;

#if !defined(DS5E_RIGHT_LED)
bool       published = false;
bool       published_passthrough = true;
ds5e_state published_state = {};
uint32_t   published_version = 0;
uint32_t   noted_version = 0;
#endif

uint32_t haptics_at_us = 0;
uint32_t logged_session = 0;
uint8_t  logged_input = 0xFF;
uint32_t logged_drops = 0;
uint32_t logged_drops_us = 0;

uint8_t usb_state()
{
    switch (usbdev::bus_state()) {
    case usbdev::BusState::Detached:   return DS5E_USB_DETACHED;
    case usbdev::BusState::Attached:   return DS5E_USB_ATTACHED;
    case usbdev::BusState::Addressed:  return DS5E_USB_ADDRESSED;
    case usbdev::BusState::Configured: return DS5E_USB_CONFIGURED;
    case usbdev::BusState::Suspended:  return DS5E_USB_SUSPENDED;
    }
    return DS5E_USB_DETACHED;
}

#if defined(DS5E_RIGHT_LED)
// Leave USB input in pure pass-through; onboard LED follows remote D-pad Right.
void publish()
{
    static bool lit = false;
    const uint8_t hat = session->input().hat;
    const bool    right = (hat == DS5E_HAT_RIGHT || hat == DS5E_HAT_UP_RIGHT || hat == DS5E_HAT_DOWN_RIGHT);
    const bool    on = right && session->input_state() == DS5E_INPUT_LIVE && auth_pad::present();
    if (lit == on) return;
    gpio_put(pins::kLedPin, on ? 1 : 0);
    lit = on;
}
#else
void publish()
{
    const bool passthrough = development && !session->session_active();
    ds5e_state state;
    memcpy(&state, &session->input(), sizeof(state));
    if (published && passthrough == published_passthrough && memcmp(&state, &published_state, sizeof(state)) == 0) {
        return;
    }
    published_version = ds5::set_input(passthrough, state);
    published_passthrough = passthrough;
    published_state = state;
    published = true;
}

void note_sent()
{
    uint32_t version = 0;
    uint32_t at_us = 0;
    if (!ds5::input_sent(version, at_us) || version != published_version || version == noted_version) return;
    noted_version = version;
    session->note_state_sent(at_us);
}
#endif

void log_changes(uint32_t now_us)
{
#if defined(DS5E_RIGHT_LED)
    static bool last_level = false;
    const bool  level = gpio_get(pins::kLedPin);
    if (level != last_level) {
        console::log("link: Right LED %s", level ? "on" : "off");
        last_level = level;
    }
#endif
    const uint32_t id = session->session_id();
    if (id != logged_session) {
        if (id != 0) {
            const ds5e::Endpoint& host = session->session_host();
            console::log("link: session %08lX opened by %lu.%lu.%lu.%lu:%u, failsafe %u ms, subscriptions %lX",
                         static_cast<unsigned long>(id),
                         static_cast<unsigned long>((host.ip >> 24) & 0xFFu),
                         static_cast<unsigned long>((host.ip >> 16) & 0xFFu),
                         static_cast<unsigned long>((host.ip >> 8) & 0xFFu),
                         static_cast<unsigned long>(host.ip & 0xFFu),
                         host.port,
                         session->failsafe_ms(),
                         static_cast<unsigned long>(session->subscriptions()));
        } else {
            console::log("link: session %08lX ended", static_cast<unsigned long>(logged_session));
        }
        logged_session = id;
    }

    const uint8_t input = session->input_state();
    if (input != logged_input) {
        logged_input = input;
        const bool local = (development || ds5::kPassthroughOnly) && !id;
        console::log("link: input %s",
                     input == DS5E_INPUT_LIVE       ? "live"
                     : input == DS5E_INPUT_FAILSAFE ? "failsafe: neutral"
                     : local                        ? "the pad's own (no session)"
                                                    : "neutral");
    }

    const uint32_t drops = session->rx_dropped();
    if (drops != logged_drops && static_cast<uint32_t>(now_us - logged_drops_us) >= kDropLogUs) {
        console::log("link: %lu datagrams dropped, last: %s",
                     static_cast<unsigned long>(drops),
                     ds5e::to_string(session->last_drop()));
        logged_drops = drops;
        logged_drops_us = now_us;
    }
}

}  // namespace

uint16_t begin(const ds5e::BoardSetup& setup)
{
    const bool hmac = setup.config.auth_mode == DS5E_AUTH_HMAC_SHA256;
    if (hmac && !setup.has_key) {
        console::log("link: HMAC mode without a key: input protocol stays off");
        return 0;
    }

    ds5e::BoardIdentity id = {};
    id.board_id = identity::board_id();
    id.firmware_version = identity::kFirmwareVersion;
    memcpy(id.label, setup.config.label, sizeof(id.label));

    uint8_t    seed[ds5e::NonceSource::kSeedSize];
    const bool strong = entropy::fill(seed, sizeof(seed));
    session = new (session_storage) ds5e::BoardSession(id, seed);
    memset(seed, 0, sizeof(seed));

    development = !hmac;
    if (hmac) {
        session->set_key(setup.key);
    } else {
        session->set_development_mode();
    }

    const uint16_t port = setup.config.port ? setup.config.port : DS5E_DEFAULT_PORT;
    console::log("link: input protocol on UDP %u, %s%s",
                 port,
                 development ? "development mode: no key checked, pad input while no session" : "HMAC",
                 strong ? "" : "; WEAK NONCE SEED");
    publish();
    return port;
}

void handle(const ds5e::Endpoint& from, const uint8_t* data, size_t length, uint32_t now_us)
{
    if (!session) return;
    session->handle_datagram(from, data, length, now_us);
    publish();
}

void poll(uint32_t now_us)
{
    if (!session) return;

    uint8_t report[64];
    size_t  length = 0;
    while (ds5::pop_output_report(report, length)) {
        session->set_output_report(report, length, now_us);
    }

    ds5e::BoardHealth health = {};
    health.usb_state = usb_state();
    health.pad_state = auth_pad::present() ? DS5E_PAD_READY : DS5E_PAD_ABSENT;
    health.poll_interval_us = ds5::poll_interval_us();
    health.ctl_forwarded = ds5::requests_forwarded();
    health.ctl_failed = ds5::requests_failed();
    session->set_health(health, now_us);

    if (static_cast<uint32_t>(now_us - haptics_at_us) >= kHapticsEveryUs) {
        haptics_at_us = now_us;
        uint8_t left = 0;
        uint8_t right = 0;
        ds5::haptic_peaks(left, right);
        session->set_haptics(left, right, now_us);
    }

#if !defined(DS5E_RIGHT_LED)
    note_sent();
#endif

    uint32_t deadline = 0;
    if (session->poll_timeout(deadline) && ds5e::time_reached(now_us, deadline)) {
        session->handle_timeout(now_us);
    }
    publish();
    log_changes(now_us);
}

bool poll_transmit(ds5e::Transmit& out)
{
    return session != nullptr && session->poll_transmit(out);
}

}  // namespace host_link
