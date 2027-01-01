#pragma once

#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

// Apply volume before queueing. SDL stream gain also changes previously queued
// audio, which would otherwise be double-scaled when switching to/from boost.
typedef struct {
    float gain, target, step, envelope;
    uint32_t remaining;
    int initialized;
} AudioGain;

// Interleaved float samples, linked across all channels to preserve the stereo
// image. Ramp live changes over 5 ms and retain the envelope across buffers.
static inline void audio_gain(AudioGain *s, float *samples, uint32_t frames, uint32_t channels,
                              uint32_t rate, float target) {
    if (!isfinite(target) || target < 0) target = 0;
    if (!s->initialized) {
        s->initialized = 1;
        s->gain = s->target = target;
    }
    if (s->target != target) {
        s->target = target;
        s->remaining = rate >= 200 ? rate / 200 : 1;
        s->step = (target - s->gain) / s->remaining;
    }
    const float release = expf(-1.0f / (0.15f * (rate ? rate : 48000)));
    for (uint32_t i = 0; i < frames; ++i, samples += channels) {
        if (s->remaining) s->gain = --s->remaining ? s->gain + s->step : target;
        float peak = 0;
        for (uint32_t c = 0; c < channels; ++c) {
            float level = fabsf(samples[c]);
            if (level > peak) peak = level;
        }
        // Instant attack, 150 ms release. Ease the ceiling from unity to 0.9
        // as boost starts so a full-scale signal doesn't jump at 100%.
        s->envelope = peak > s->envelope ? peak : s->envelope * release + peak * (1 - release);
        float ceiling = s->gain <= 1 ? 1 : s->gain >= 1.1f ? 0.9f : 2 - s->gain;
        // Track the input peak so old boost cannot attenuate the signal
        // after returning to unity or below.
        float scale = s->envelope * s->gain > ceiling ? ceiling / s->envelope : s->gain;
        for (uint32_t c = 0; c < channels; ++c) samples[c] *= scale;
    }
}

// SDL reports queued bytes in the input format, device periods in output frames.
static inline int audio_queue_bytes(uint32_t rate, uint32_t channels, int device_rate,
                                    int period, int floor_ms) {
    if (device_rate <= 0) device_rate = 48000;
    if (period <= 0) period = 1024;
    int64_t frames = (2LL * period * rate + device_rate - 1) / device_rate;
    int64_t floor_frames = floor_ms > 0 ? ((int64_t)floor_ms * rate + 999) / 1000 : 0;
    return (int)((frames > floor_frames ? frames : floor_frames) * channels * sizeof(float));
}

#define AUDIO_PREROLL_CLOSED UINT64_MAX
#define AUDIO_PREROLL_DEFAULT_MS 20u
#define AUDIO_PREROLL_MAX_MS 250u

// Lock-free monotonic preroll gate. UINT64_MAX means closed/inactive.
typedef struct {
    _Atomic uint64_t deadline_ns;
} AudioPreroll;

static inline void audio_preroll_close(AudioPreroll *p) {
    if (!p) return;
    atomic_store_explicit(&p->deadline_ns, AUDIO_PREROLL_CLOSED, memory_order_relaxed);
}

static inline bool audio_preroll_active(const AudioPreroll *p) {
    return p && atomic_load_explicit(&p->deadline_ns, memory_order_relaxed) != AUDIO_PREROLL_CLOSED;
}

static inline void audio_preroll_start(AudioPreroll *p, uint64_t now_ns, uint32_t lead_ms) {
    if (!p) return;
    if (lead_ms == 0) {
        audio_preroll_close(p);
        return;
    }
    uint64_t lead_ns = (uint64_t)lead_ms * 1000000ull;
    uint64_t deadline = now_ns >= (UINT64_MAX - lead_ns) ? (UINT64_MAX - 1) : (now_ns + lead_ns);
    atomic_store_explicit(&p->deadline_ns, deadline, memory_order_release);
}

// Returns leading silence frames to emit before real audio: 0 once now_ns >= deadline_ns
// or when closed, capped at max_frames.
static inline uint32_t audio_preroll_silence_frames(const AudioPreroll *p, uint64_t now_ns,
                                                    uint32_t rate, uint32_t max_frames) {
    if (!p || rate == 0 || max_frames == 0) return 0;
    uint64_t deadline = atomic_load_explicit(&p->deadline_ns, memory_order_acquire);
    if (deadline == AUDIO_PREROLL_CLOSED || now_ns >= deadline) return 0;
    uint64_t rem_ns = deadline - now_ns;
    uint64_t sec = rem_ns / 1000000000ull;
    uint64_t nsec = rem_ns % 1000000000ull;
    if (sec > (uint64_t)max_frames / rate) return max_frames;
    uint64_t frames = sec * (uint64_t)rate;
    if (nsec) {
        uint64_t frac = (nsec * (uint64_t)rate + 999999999ull) / 1000000000ull;
        if (frac >= (uint64_t)max_frames - frames) return max_frames;
        frames += frac;
    }
    return (uint32_t)frames;
}

static inline uint32_t audio_preroll_parse_ms(const char *val) {
    if (!val) return AUDIO_PREROLL_DEFAULT_MS;
    while (*val == ' ' || *val == '\t' || *val == '\r' || *val == '\n') val++;
    if (*val == '\0') return AUDIO_PREROLL_DEFAULT_MS;
    int saved_errno = errno;
    errno = 0;
    char *end = NULL;
    long long parsed = strtoll(val, &end, 10);
    int parse_errno = errno;
    errno = saved_errno;
    if (end == val) return AUDIO_PREROLL_DEFAULT_MS;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
    if (*end != '\0') return AUDIO_PREROLL_DEFAULT_MS;
    if (parse_errno == ERANGE) return parsed < 0 ? 0u : AUDIO_PREROLL_MAX_MS;
    if (parsed <= 0) return 0u;
    if (parsed >= (long long)AUDIO_PREROLL_MAX_MS) return AUDIO_PREROLL_MAX_MS;
    return (uint32_t)parsed;
}

// Reads CEUS_AUDIO_PREROLL_MS (default 20 ms, clamped to [0, 250]; 0 disables preroll).
static inline uint32_t audio_preroll_ms_from_env(void) {
    return audio_preroll_parse_ms(getenv("CEUS_AUDIO_PREROLL_MS"));
}
