// The host link: the board side of the input protocol. MIT License. See host_link.h.
#include "host_link.h"

#include <Arduino.h>
#include <ds5e/board_session.hpp>
#include <new>
#include <string.h>

#include "audio_relay.h"
#include "auth_pad.h"
#include "console.h"
#include "ds5_mirror.h"
#include "entropy.h"
#include "identity.h"
#include "usb_device.h"

namespace host_link {
namespace {

constexpr uint32_t kHapticsEveryUs = 10'000;  // FEEDBACK changes go out at most every 10 ms anyway
constexpr uint32_t kDropLogUs = 1'000'000;

alignas(ds5e::BoardSession) uint8_t session_storage[sizeof(ds5e::BoardSession)];
ds5e::BoardSession* session = nullptr;
bool                development = false;

#if !defined(DS5E_RIGHT_LED)
// What the mirror was given last, so that only changes go out.
bool       published = false;
bool       published_passthrough = true;
ds5e_state published_state;
uint32_t   published_version = 0;
uint32_t   noted_version = 0;  // the version note_state_sent() was called for
#endif
uint32_t   haptics_at_us = 0;

uint32_t logged_session = 0;
uint8_t  logged_input = 0xFF;
uint32_t logged_drops = 0;
uint32_t logged_drops_us = 0;

uint8_t usb_state()
{
    switch (usbdev::bus_state()) {
    case usbdev::BusState::Detached: return DS5E_USB_DETACHED;
    case usbdev::BusState::Attached: return DS5E_USB_ATTACHED;
    case usbdev::BusState::Addressed: return DS5E_USB_ADDRESSED;
    case usbdev::BusState::Configured: return DS5E_USB_CONFIGURED;
    case usbdev::BusState::Suspended: return DS5E_USB_SUSPENDED;
    }
    return DS5E_USB_DETACHED;
}

#if defined(DS5E_RIGHT_LED)
// Leave the mirror in its initial pass-through state for the entire run. The LED follows
// the Right contact, including diagonals. Recheck pad presence even without new datagrams.
void publish()
{
    static bool lit = false;
    const uint8_t hat = session->input().hat;
    const bool right = hat == DS5E_HAT_RIGHT || hat == DS5E_HAT_UP_RIGHT || hat == DS5E_HAT_DOWN_RIGHT;
    const bool on = right && session->input_state() == DS5E_INPUT_LIVE && auth_pad::present();
    if (lit == on) return;
    digitalWriteFast(LED_BUILTIN, on);
    lit = on;
}
#else
// Gives the mirror the session's state, or passthrough, when that changed.
void publish()
{
    const bool passthrough = development && !session->session_active();
    ds5e_state state;
    memcpy(&state, &session->input(), sizeof state);
    if (published && passthrough == published_passthrough && memcmp(&state, &published_state, sizeof state) == 0) return;
    published_version = ds5::set_input(passthrough, state);
    published_passthrough = passthrough;
    published_state = state;
    published = true;
}

// The first report that carried the newest state went to the console: the session measures the
// delay from its STATE (STATUS rx_to_usb_us).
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
    // Sample the pin separately from the write so the bench log reflects its actual level.
    static bool last_level = false;
    const bool level = digitalReadFast(LED_BUILTIN);
    if (level != last_level) {
        console::log("link: Right LED %s", level ? "on" : "off");
        last_level = level;
    }
#endif
    const uint32_t id = session->session_id();
    if (id != logged_session) {
        if (id) {
            const ds5e::Endpoint& host = session->session_host();
            console::log("link: session %08lX opened by %lu.%lu.%lu.%lu:%u, failsafe %u ms, subscriptions %lX",
                         static_cast<unsigned long>(id), host.ip >> 24 & 0xFFul, host.ip >> 16 & 0xFFul,
                         host.ip >> 8 & 0xFFul, host.ip & 0xFFul, host.port, session->failsafe_ms(),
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
        console::log("link: input %s", input == DS5E_INPUT_LIVE       ? "live"
                                        : input == DS5E_INPUT_FAILSAFE ? "failsafe: neutral"
                                        : local                        ? "the pad's own (no session)"
                                                                       : "neutral");
    }
    const uint32_t drops = session->rx_dropped();
    if (drops != logged_drops && now_us - logged_drops_us >= kDropLogUs) {
        console::log("link: %lu datagrams dropped, the last: %s", static_cast<unsigned long>(drops),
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
        console::log("link: HMAC mode without a key: the input protocol stays off");
        return 0;
    }
    ds5e::BoardIdentity identity;
    identity.board_id = identity::board_id();
    identity.firmware_version = identity::kFirmwareVersion;
    memcpy(identity.label, setup.config.label, sizeof identity.label);
    uint8_t seed[ds5e::NonceSource::kSeedSize];
    const bool strong = entropy::fill(seed, sizeof seed);
    session = new (session_storage) ds5e::BoardSession(identity, seed);
    memset(seed, 0, sizeof seed);
    development = !hmac;
    if (hmac) {
        session->set_key(setup.key);
    } else {
        session->set_development_mode();
    }
    const uint16_t port = setup.config.port ? setup.config.port : DS5E_DEFAULT_PORT;
    console::log("link: input protocol on UDP %u, %s%s", port,
                 development ? "development mode: no key checked, the pad's own input while no session" : "HMAC",
                 strong ? "" : "; WEAK NONCE SEED, the TRNG failed");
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
    uint8_t report[64];  // the console's output endpoint takes at most 64 bytes
    size_t length = 0;
    while (ds5::pop_output_report(report, length)) session->set_output_report(report, length, now_us);

    ds5e::BoardHealth health;
    health.usb_state = usb_state();
    health.pad_state = auth_pad::present() ? DS5E_PAD_READY : DS5E_PAD_ABSENT;
    health.poll_interval_us = ds5::poll_interval_us();
    health.ctl_forwarded = ds5::requests_forwarded();
    health.ctl_failed = ds5::requests_failed();
    session->set_health(health, now_us);

    if (now_us - haptics_at_us >= kHapticsEveryUs) {
        haptics_at_us = now_us;
        uint8_t left = 0;
        uint8_t right = 0;
        audio_relay::haptic_peaks(left, right);
        session->set_haptics(left, right, now_us);
    }

#if !defined(DS5E_RIGHT_LED)
    // LED-only states never travel over USB, so their rx_to_usb_us stays pending.
    note_sent();
#endif
    uint32_t deadline = 0;
    if (session->poll_timeout(deadline) && ds5e::time_reached(now_us, deadline)) session->handle_timeout(now_us);
    publish();
    log_changes(now_us);
}

bool poll_transmit(ds5e::Transmit& out) { return session && session->poll_transmit(out); }

}  // namespace host_link
