// Standalone unit test for lock-free monotonic audio preroll and audio_output.h helpers.
// Build: clang -std=c11 -O2 -Wall -Wextra -Werror -Iruntime tools/test_audio_preroll.c -lm -o build/test_audio_preroll.exe
#undef NDEBUG
#include "audio_output.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

static void set_env_var(const char *name, const char *val) {
#ifdef _WIN32
    assert(_putenv_s(name, val ? val : "") == 0);
#else
    if (val) assert(setenv(name, val, 1) == 0);
    else assert(unsetenv(name) == 0);
#endif
}

static void test_closed_and_null(void) {
    AudioPreroll p;
    audio_preroll_close(&p);
    assert(!audio_preroll_active(&p));
    assert(!audio_preroll_active(NULL));
    assert(audio_preroll_silence_frames(&p, 0, 48000, 12000) == 0);
    assert(audio_preroll_silence_frames(&p, 1000000000ull, 48000, 12000) == 0);
    assert(audio_preroll_silence_frames(&p, UINT64_MAX - 1, 48000, 12000) == 0);
    assert(audio_preroll_silence_frames(NULL, 1000, 48000, 12000) == 0);

    // Zero-initialized struct (deadline_ns == 0) is also inactive for any monotonic timestamp.
    AudioPreroll zeroed = {0};
    assert(audio_preroll_silence_frames(&zeroed, 0, 48000, 12000) == 0);
    assert(audio_preroll_silence_frames(&zeroed, 5000000ull, 48000, 12000) == 0);

    // NULL start/close must be safe no-ops.
    audio_preroll_close(NULL);
    audio_preroll_start(NULL, 1000, 20);
}

static void test_armed_timestamps(void) {
    AudioPreroll p;
    const uint64_t t0 = 5000000000ull;  // 5.0 s
    audio_preroll_start(&p, t0, 20);    // deadline = t0 + 20 ms
    assert(audio_preroll_active(&p));

    // Exact 20 ms remaining at 48 kHz -> 960 frames.
    assert(audio_preroll_silence_frames(&p, t0, 48000, 12000) == 960);
    // Exact 20 ms remaining at 44.1 kHz -> 882 frames.
    assert(audio_preroll_silence_frames(&p, t0, 44100, 12000) == 882);
    // Halfway (10 ms remaining) at 48 kHz -> 480 frames.
    assert(audio_preroll_silence_frames(&p, t0 + 10000000ull, 48000, 12000) == 480);
    // 5 ms remaining at 48 kHz -> 240 frames.
    assert(audio_preroll_silence_frames(&p, t0 + 15000000ull, 48000, 12000) == 240);
    // 1 ns before deadline -> rounds up to 1 frame (still before deadline).
    assert(audio_preroll_silence_frames(&p, t0 + 20000000ull - 1, 48000, 12000) == 1);
    // Exactly at deadline -> 0 frames.
    assert(audio_preroll_silence_frames(&p, t0 + 20000000ull, 48000, 12000) == 0);
    // Past deadline -> 0 frames.
    assert(audio_preroll_silence_frames(&p, t0 + 20000001ull, 48000, 12000) == 0);
    assert(audio_preroll_silence_frames(&p, t0 + 500000000ull, 48000, 12000) == 0);
}

static void test_clamping_and_edge_cases(void) {
    AudioPreroll p;
    const uint64_t t0 = 1000000000ull;
    audio_preroll_start(&p, t0, 20);  // 960 frames at 48 kHz

    // Clamping to max_frames.
    assert(audio_preroll_silence_frames(&p, t0, 48000, 512) == 512);
    assert(audio_preroll_silence_frames(&p, t0, 48000, 960) == 960);
    assert(audio_preroll_silence_frames(&p, t0, 48000, 959) == 959);
    assert(audio_preroll_silence_frames(&p, t0, 48000, 1) == 1);
    assert(audio_preroll_silence_frames(&p, t0, 48000, 0) == 0);

    // Zero sample rate must return 0 without dividing by zero.
    assert(audio_preroll_silence_frames(&p, t0, 0, 12000) == 0);

    // lead_ms == 0 closes immediately.
    audio_preroll_start(&p, t0, 0);
    assert(!audio_preroll_active(&p));
    assert(audio_preroll_silence_frames(&p, t0, 48000, 12000) == 0);

    // Multi-second lead_ms must not overflow and must clamp cleanly to max_frames.
    audio_preroll_start(&p, t0, 2000);  // 2 seconds = 96000 frames at 48 kHz
    assert(audio_preroll_silence_frames(&p, t0, 48000, 100000) == 96000);
    assert(audio_preroll_silence_frames(&p, t0, 48000, 12000) == 12000);
    assert(audio_preroll_silence_frames(&p, t0, 48000, 48000) == 48000);

    // Near UINT64_MAX must saturate safely without wrapping around or colliding with CLOSED.
    const uint64_t near_max = UINT64_MAX - 5000000ull;  // 5 ms below UINT64_MAX
    audio_preroll_start(&p, near_max, 20);
    uint32_t sat = audio_preroll_silence_frames(&p, near_max, 48000, 12000);
    assert(sat > 0 && sat <= 240);
    assert(audio_preroll_silence_frames(&p, UINT64_MAX - 1, 48000, 12000) == 0);
    assert(audio_preroll_silence_frames(&p, UINT64_MAX, 48000, 12000) == 0);
}

static void test_rearm_after_close_and_flush(void) {
    AudioPreroll p;
    audio_preroll_close(&p);
    assert(audio_preroll_silence_frames(&p, 1000000ull, 48000, 12000) == 0);

    // First start.
    audio_preroll_start(&p, 100000000ull, 20);
    assert(audio_preroll_active(&p));
    assert(audio_preroll_silence_frames(&p, 100000000ull, 48000, 12000) == 960);

    // Close (consumed or flushed).
    audio_preroll_close(&p);
    assert(!audio_preroll_active(&p));
    assert(audio_preroll_silence_frames(&p, 100000000ull, 48000, 12000) == 0);

    // Re-arm after flush with a different lead time.
    audio_preroll_start(&p, 200000000ull, 35);
    assert(audio_preroll_active(&p));
    assert(audio_preroll_silence_frames(&p, 200000000ull, 48000, 12000) == 1680);
    assert(audio_preroll_silence_frames(&p, 215000000ull, 48000, 12000) == 960);
    assert(audio_preroll_silence_frames(&p, 235000000ull, 48000, 12000) == 0);

    // Re-arm again after expiry.
    audio_preroll_start(&p, 300000000ull, 10);
    assert(audio_preroll_silence_frames(&p, 300000000ull, 48000, 12000) == 480);
}

static void test_env_parsing_and_clamping(void) {
    // Pure parser checks.
    assert(audio_preroll_parse_ms(NULL) == AUDIO_PREROLL_DEFAULT_MS);
    assert(audio_preroll_parse_ms("") == AUDIO_PREROLL_DEFAULT_MS);
    assert(audio_preroll_parse_ms("   \t ") == AUDIO_PREROLL_DEFAULT_MS);
    assert(audio_preroll_parse_ms("abc") == AUDIO_PREROLL_DEFAULT_MS);
    assert(audio_preroll_parse_ms("15ms") == AUDIO_PREROLL_DEFAULT_MS);
    assert(audio_preroll_parse_ms("+") == AUDIO_PREROLL_DEFAULT_MS);
    assert(audio_preroll_parse_ms("-") == AUDIO_PREROLL_DEFAULT_MS);
    assert(audio_preroll_parse_ms("--5") == AUDIO_PREROLL_DEFAULT_MS);

    assert(audio_preroll_parse_ms("0") == 0);
    assert(audio_preroll_parse_ms("-0") == 0);
    assert(audio_preroll_parse_ms("1") == 1);
    assert(audio_preroll_parse_ms("20") == 20);
    assert(audio_preroll_parse_ms("  42 \t") == 42);
    assert(audio_preroll_parse_ms("+60") == 60);
    assert(audio_preroll_parse_ms("250") == 250);
    assert(audio_preroll_parse_ms("251") == 250);
    assert(audio_preroll_parse_ms("1000000") == 250);
    assert(audio_preroll_parse_ms("999999999999999999999999999999") == 250);
    assert(audio_preroll_parse_ms("-1") == 0);
    assert(audio_preroll_parse_ms("-50") == 0);
    assert(audio_preroll_parse_ms("-999999999999999999999999999999") == 0);

    // Environment variable checks + errno preservation.
    errno = EINVAL;
    set_env_var("CEUS_AUDIO_PREROLL_MS", NULL);
    assert(audio_preroll_ms_from_env() == 20);
    assert(errno == EINVAL);

    set_env_var("CEUS_AUDIO_PREROLL_MS", "0");
    assert(audio_preroll_ms_from_env() == 0);

    set_env_var("CEUS_AUDIO_PREROLL_MS", "35");
    assert(audio_preroll_ms_from_env() == 35);

    set_env_var("CEUS_AUDIO_PREROLL_MS", "999");
    assert(audio_preroll_ms_from_env() == 250);

    set_env_var("CEUS_AUDIO_PREROLL_MS", "-10");
    assert(audio_preroll_ms_from_env() == 0);

    set_env_var("CEUS_AUDIO_PREROLL_MS", "not-a-number");
    assert(audio_preroll_ms_from_env() == 20);

    set_env_var("CEUS_AUDIO_PREROLL_MS", NULL);
}

static void test_existing_audio_helpers(void) {
    // Verify existing audio_gain behavior.
    AudioGain g = {0};
    float samples[4] = {0.0f, -0.25f, 0.25f, 0.1f};
    audio_gain(&g, samples, 2, 2, 48000, 2.0f);
    assert(samples[0] == 0.0f);
    assert(fabsf(samples[1] + 0.5f) < 1e-6f);
    assert(fabsf(samples[2] - 0.5f) < 1e-6f);
    assert(fabsf(samples[3] - 0.2f) < 1e-6f);

    // Peak limiter under boost keeps stereo image linked and caps at 0.9.
    g = (AudioGain){0};
    float loud[2] = {1.0f, -0.5f};
    audio_gain(&g, loud, 1, 2, 48000, 4.0f);
    assert(fabsf(loud[0] - 0.9f) < 1e-6f);
    assert(fabsf(loud[1] + 0.45f) < 1e-6f);

    // Verify existing audio_queue_bytes behavior.
    assert(audio_queue_bytes(48000, 2, 48000, 512, 64) == 3072 * 8);
    assert(audio_queue_bytes(48000, 2, 44100, 512, 0) == 1115 * 8);
    assert(audio_queue_bytes(24000, 6, 48000, 512, 0) == 512 * 24);
    assert(audio_queue_bytes(48000, 1, 0, 0, 0) == 2048 * 4);
}

int main(void) {
    test_closed_and_null();
    test_armed_timestamps();
    test_clamping_and_edge_cases();
    test_rearm_after_close_and_flush();
    test_env_parsing_and_clamping();
    test_existing_audio_helpers();
    puts("Audio preroll and audio_output helpers passed");
    return 0;
}
