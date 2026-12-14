// The console's speaker stream, relayed to the auth pad. MIT License. See audio_relay.h.
#include "audio_relay.h"

#include <Arduino.h>
#include <math.h>
#include <string.h>

#include "auth_pad.h"
#include "console.h"

namespace audio_relay {
namespace {

constexpr uint32_t kChannels = 4;
constexpr uint32_t kSampleBytes = 2 * kChannels;
constexpr uint32_t kNominal = 48;        // samples a 1 ms frame
constexpr uint32_t kFifoSamples = 1024;  // about 21 ms
constexpr uint32_t kFrameMask = 0x7FF;
constexpr int32_t  kMinAhead = 2;        // a nearer frame may be running already
constexpr int32_t  kLead = 4;            // pad frames filled ahead of the current one
constexpr int32_t  kTarget = 240;        // samples between the console and the pad, about 5 ms
constexpr int32_t  kBand = 24;
constexpr uint32_t kAdjustEvery = 8;     // pad packets at least between two one-sample corrections
constexpr uint32_t kStartLevel = 4 * kNominal;
constexpr uint32_t kQuietMs = 5;         // no console packet for this long: its stream is off
constexpr uint32_t kSweepMs = 10;
constexpr uint32_t kLogMs = 10'000;

// Shared with the USB1 interrupt (push); loop() masks both USB interrupts around its accesses.
int16_t           fifo[kFifoSamples][kChannels];
uint32_t          fifo_read, fifo_write;  // samples, free running
bool              output_on;
bool              running;
uint32_t          next_frame;   // the pad frame to fill next
int32_t           average_x16;  // samples in flight, smoothed, x16
uint32_t          since_adjust;  // pad packets since the last correction
int32_t           correction;    // -1, 0 or +1 sample for the next pad packet
volatile uint32_t last_packet_ms;
uint8_t           packet[auth_pad::kSpeakerPacketMax] __attribute__((aligned(4)));

uint8_t  tone_channels;
uint32_t tone_until_ms;
uint32_t tone_phase;
uint32_t tone_step;
int32_t  tone_amplitude;
int16_t  sine[256];

struct Counters {
    uint32_t packets_in, bytes_in, odd_packets;
    uint32_t frames_out, longer, shorter, short_packets, late, starts, stops, overruns;
    uint16_t peak[kChannels];  // largest magnitude since the last log line
};
Counters counters;
uint16_t haptic_peak[2];  // channels 3 and 4 since haptic_peaks() last read them

class Mask {
public:
    Mask() : device_(NVIC_IS_ENABLED(IRQ_USB1)), host_(NVIC_IS_ENABLED(IRQ_USB2))
    {
        NVIC_DISABLE_IRQ(IRQ_USB1);
        NVIC_DISABLE_IRQ(IRQ_USB2);
    }
    ~Mask()
    {
        if (host_) NVIC_ENABLE_IRQ(IRQ_USB2);
        if (device_) NVIC_ENABLE_IRQ(IRQ_USB1);
    }
    Mask(const Mask&) = delete;
    Mask& operator=(const Mask&) = delete;

private:
    bool device_;
    bool host_;
};

uint32_t level() { return fifo_write - fifo_read; }

// a - b between two 11-bit frame numbers, -1024 to 1023.
int32_t frame_diff(uint32_t a, uint32_t b) { return static_cast<int32_t>((a - b + 1024) & kFrameMask) - 1024; }

bool tone_on(uint32_t now_ms) { return tone_channels && static_cast<int32_t>(tone_until_ms - now_ms) > 0; }

// One pad packet of `count` samples: `take` from the FIFO, silence after them, plus the test tone.
void build(uint32_t count, uint32_t take, bool tone)
{
    for (uint32_t i = 0; i < count; ++i) {
        int16_t s[kChannels] = {};
        if (i < take) {
            memcpy(s, fifo[fifo_read % kFifoSamples], kSampleBytes);
            ++fifo_read;
        }
        if (tone) {
            const int32_t t = tone_amplitude * sine[tone_phase >> 24] / 32767;
            tone_phase += tone_step;
            for (uint32_t c = 0; c < kChannels; ++c) {
                if (!(tone_channels & (1u << c))) continue;
                const int32_t v = s[c] + t;
                s[c] = static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            }
        }
        memcpy(packet + i * kSampleBytes, s, kSampleBytes);
    }
}

// Fills the pad's frames up to kLead ahead of the current one, as far as there are samples.
void pump()
{
    if (!output_on || !auth_pad::speaker_ready()) {
        running = false;
        return;
    }
    const bool tone = tone_on(millis());
    uint32_t microframe = 0;
    const uint32_t now = auth_pad::frame_now(&microframe);
    if (!running) {
        if (level() < kStartLevel && !tone) return;
        running = true;
        next_frame = (now + kMinAhead) & kFrameMask;
        average_x16 = kTarget * 16;
        since_adjust = 0;
        correction = 0;
        ++counters.starts;
    }
    if (frame_diff(next_frame, now) < kMinAhead) {  // this ran late: the frames that began go without
        ++counters.late;
        next_frame = (now + kMinAhead) & kFrameMask;
    }
    while (frame_diff(next_frame, now) <= kLead) {
        const int32_t ahead = frame_diff(next_frame, now);
        const uint32_t have = level();
        // A correction stays decided until a packet carries it.
        if (have && !correction && since_adjust >= kAdjustEvery) {
            if (average_x16 > (kTarget + kBand) * 16) correction = 1;
            else if (average_x16 < (kTarget - kBand) * 16) correction = -1;
        }
        uint32_t count = static_cast<uint32_t>(static_cast<int32_t>(kNominal) + correction);
        const uint32_t take = have < count ? have : count;
        if (take < count && !tone) {
            if (ahead > kMinAhead) break;  // the console's next packet comes in time
            if (!take) {                   // the console stopped sending
                running = false;
                ++counters.stops;
                break;
            }
            count = take;  // late: what there is
            ++counters.short_packets;
        }
        if (have) {
            // Samples in flight: the FIFO, the packets queued for the frames before next_frame, and
            // what is left of the current frame's packet (6 samples a microframe). Moving samples
            // from the FIFO into packets leaves it as it is.
            const int32_t total = static_cast<int32_t>(have) + static_cast<int32_t>(kNominal) * (ahead - 1) +
                                  6 * (8 - static_cast<int32_t>(microframe));
            average_x16 += (total * 16 - average_x16) / 8;
        }
        build(count, take, tone);
        if (!auth_pad::speaker_submit(next_frame, packet, count * kSampleBytes)) {
            running = false;
            break;
        }
        if (correction && static_cast<int32_t>(count) == static_cast<int32_t>(kNominal) + correction) {
            if (correction > 0) ++counters.longer;
            else ++counters.shorter;
            correction = 0;
            since_adjust = 0;
        } else {
            ++since_adjust;
        }
        ++counters.frames_out;
        next_frame = (next_frame + 1) & kFrameMask;
    }
}

void log_lines(uint32_t now)
{
    static uint32_t logged_ms;
    static uint32_t logged_in, logged_submitted;
    static uint8_t  logged_changes;
    static bool     reported_first;

    auth_pad::SpeakerStats pad;
    auth_pad::speaker_stats(pad);
    if (pad.mode_changes != logged_changes) {
        logged_changes = pad.mode_changes;
        console::log("audio: pad descriptors switched to %s mode (%lu skipped, %lu errors, last status %02X)",
                     pad.mode == static_cast<uint8_t>(auth_pad::SplitMode::Plain) ? "plain" : "split",
                     static_cast<unsigned long>(pad.not_run), static_cast<unsigned long>(pad.errors),
                     pad.last_error);
    }
    if (!reported_first && pad.done) {
        reported_first = true;
        console::log("audio: the pad took its first packets (%s mode)",
                     pad.mode == static_cast<uint8_t>(auth_pad::SplitMode::Plain) ? "plain" : "split");
    }
    if (now - logged_ms < kLogMs) return;
    logged_ms = now;
    Counters c;
    uint32_t fifo_level;
    {
        Mask mask;
        c = counters;
        memset(counters.peak, 0, sizeof counters.peak);
        fifo_level = level();
    }
    if (c.packets_in == logged_in && pad.submitted == logged_submitted) return;  // nothing new
    logged_in = c.packets_in;
    logged_submitted = pad.submitted;
    console::log("audio: in %lu pkts %lu B%s; pad ep %u max %u %s: %lu queued, %lu sent, %lu err (%02X), "
                 "%lu skipped, %lu refused",
                 static_cast<unsigned long>(c.packets_in), static_cast<unsigned long>(c.bytes_in),
                 c.odd_packets ? " ODD" : "", pad.endpoint, pad.max_packet,
                 pad.mode == static_cast<uint8_t>(auth_pad::SplitMode::Plain) ? "plain" : "split",
                 static_cast<unsigned long>(pad.submitted), static_cast<unsigned long>(pad.done),
                 static_cast<unsigned long>(pad.errors), pad.last_error, static_cast<unsigned long>(pad.not_run),
                 static_cast<unsigned long>(pad.refused));
    console::log("audio: fifo %lu, +%lu/-%lu, %lu short, %lu late, %lu starts, %lu stops, %lu overruns; "
                 "peaks %u %u %u %u",
                 static_cast<unsigned long>(fifo_level), static_cast<unsigned long>(c.longer),
                 static_cast<unsigned long>(c.shorter), static_cast<unsigned long>(c.short_packets),
                 static_cast<unsigned long>(c.late), static_cast<unsigned long>(c.starts),
                 static_cast<unsigned long>(c.stops), static_cast<unsigned long>(c.overruns), c.peak[0], c.peak[1],
                 c.peak[2], c.peak[3]);
}

}  // namespace

void begin()
{
    for (int i = 0; i < 256; ++i) sine[i] = static_cast<int16_t>(lroundf(32767.0f * sinf(i * 6.2831853f / 256.0f)));
}

void push(const uint8_t* data, size_t length)
{
    ++counters.packets_in;
    counters.bytes_in += length;
    last_packet_ms = millis();
    if (length % kSampleBytes) ++counters.odd_packets;
    const uint32_t n = length / kSampleBytes;
    for (uint32_t i = 0; i < n; ++i) {
        int16_t s[kChannels];
        memcpy(s, data + i * kSampleBytes, kSampleBytes);
        for (uint32_t c = 0; c < kChannels; ++c) {
            const uint16_t a = static_cast<uint16_t>(s[c] < 0 ? -static_cast<int32_t>(s[c]) : s[c]);
            if (a > counters.peak[c]) counters.peak[c] = a;
            if (c >= 2 && a > haptic_peak[c - 2]) haptic_peak[c - 2] = a;
        }
        if (!output_on) continue;
        if (level() >= kFifoSamples) {  // the pad side stopped taking samples: lose the oldest
            ++fifo_read;
            ++counters.overruns;
        }
        memcpy(fifo[fifo_write % kFifoSamples], s, kSampleBytes);
        ++fifo_write;
    }
    if (output_on) pump();
}

bool set_output(bool on)
{
    Mask mask;
    if (on == output_on) return false;
    output_on = on;
    fifo_read = fifo_write;
    running = false;
    return true;
}

bool wants_stream() { return tone_on(millis()); }

void poll()
{
    const uint32_t now = millis();
    if (now - last_packet_ms > kQuietMs) {  // no console stream
        Mask mask;
        if (tone_on(now)) {
            pump();  // the tone alone
        } else if (running) {  // the console stopped: what is left would play late at its next start
            running = false;
            ++counters.stops;
            fifo_read = fifo_write;
        }
    }
    static uint32_t swept_ms;
    if (now - swept_ms >= kSweepMs) {
        swept_ms = now;
        auth_pad::speaker_sweep();
        log_lines(now);
    }
}

void haptic_peaks(uint8_t& left, uint8_t& right)
{
    uint16_t peak[2];
    {
        Mask mask;
        peak[0] = haptic_peak[0];
        peak[1] = haptic_peak[1];
        haptic_peak[0] = haptic_peak[1] = 0;
    }
    left = static_cast<uint8_t>((peak[0] * 255u + 16384u) / 32768u);
    right = static_cast<uint8_t>((peak[1] * 255u + 16384u) / 32768u);
}

void tone(uint8_t channels, uint16_t hz, uint16_t amplitude, uint16_t ms)
{
    {
        Mask mask;
        tone_channels = channels & 0x0F;
        tone_step = static_cast<uint32_t>((static_cast<uint64_t>(hz) << 32) / 48000u);
        tone_amplitude = amplitude > 32767 ? 32767 : amplitude;
        tone_until_ms = millis() + ms;
    }
    console::log("audio: test tone %u Hz, amplitude %u, channels %X, %u ms", hz, amplitude, channels & 0x0F, ms);
}

}  // namespace audio_relay
