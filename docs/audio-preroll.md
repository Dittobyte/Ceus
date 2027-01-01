# Audio preroll

## What it is for

When an audio stream starts for the first time, transitions from stopped to
started, or resumes right after `FlushAudioOutBuffers`, the SDL playback stream
starts empty. If the audio device pulls immediately before the game has built
queue headroom, players can hear a startup pop, click, or brief underrun gap.

Ceus uses a lock-free monotonic preroll gate (`AudioPreroll` in
`runtime/audio_output.h`) wired into both `audout:u` and `audren:u` in
`runtime/services/audio.c`. When playback begins or resumes after a flush, the
gate arms a short monotonic deadline (`now_ns + lead_ms`). Before pushing the
first real PCM frames into SDL, the audio output thread computes the remaining
silence frames up to that deadline, tops up the SDL stream with zeroed float
frames, and closes the gate so all subsequent buffers stream continuously.

## Working example

Run Ceus with a custom 30 ms preroll (PowerShell):

```powershell
$env:CEUS_AUDIO_PREROLL_MS = "30"
.\build\Ceus.exe --play
```

Disable preroll completely (MSYS2 / Linux / macOS):

```sh
CEUS_AUDIO_PREROLL_MS=0 ./build/Ceus.exe --play
```

Build and run the standalone unit test (MSYS2 UCRT64 / clang):

```sh
clang -std=c11 -O2 -Wall -Wextra -Werror -Iruntime tools/test_audio_preroll.c -lm -o build/test_audio_preroll.exe
./build/test_audio_preroll.exe
rm -f build/test_audio_preroll.exe
```

## Options

| Environment variable | Default | Range | Behavior |
|---|---|---|---|
| `CEUS_AUDIO_PREROLL_MS` | `20` | `0` – `250` (ms) | Leading silence window armed on stream start and post-flush resume. `0` disables preroll. Negative integers clamp to `0`; integers above `250` clamp to `250`; unset, empty, or non-numeric values fall back to `20`. |

### C helper API (`runtime/audio_output.h`)

- `AudioPreroll`: holds `_Atomic uint64_t deadline_ns` (`UINT64_MAX` = closed).
- `audio_preroll_close(AudioPreroll *p)`: sets `deadline_ns` to `UINT64_MAX` (relaxed).
- `audio_preroll_active(const AudioPreroll *p)`: lock-free relaxed fast-path predicate returning `true` when `p` is non-null and `deadline_ns != AUDIO_PREROLL_CLOSED`; callers check it before reading the monotonic clock so steady-state streaming avoids timer syscalls.
- `audio_preroll_start(AudioPreroll *p, uint64_t now_ns, uint32_t lead_ms)`: arms `deadline_ns = now_ns + lead_ms * 1e6` (release, overflow-safe). Setting `lead_ms == 0` closes immediately.
- `audio_preroll_silence_frames(const AudioPreroll *p, uint64_t now_ns, uint32_t rate, uint32_t max_frames)`: returns the remaining silence frame count before `deadline_ns` (acquire, ceiling-rounded, clamped to `max_frames`), or `0` once `now_ns >= deadline_ns`, when closed, or if `rate == 0`.
- `audio_preroll_parse_ms(const char *val)` / `audio_preroll_ms_from_env(void)`: parses and clamps `CEUS_AUDIO_PREROLL_MS` without clobbering `errno`.

## What comes out

- On `audout:u` startup, `Start` (`1 -> 0`), or the first buffer after `FlushAudioOutBuffers`, `audout_thread` pushes up to `CEUS_AUDIO_PREROLL_MS` of zeroed float frames into the SDL stream ahead of the first real PCM frames (subtracting any frames already queued in SDL) and then closes the gate.
- On `audren:u` `Start` (`1 -> 0`), `renderer_tick` tops up any missing silence headroom before pushing the first rendered frame and then closes the gate.
- Startup log lines report the active preroll value:
  - `[audout] queue: ... ms ahead of the device (period ... frames at ... Hz, preroll 20 ms)`
  - `[audren] device ... Hz, ... frames/period; queue target ... samples (preroll 20 ms)`
- Guest-visible timing, buffer release order, WAV capture (`CEUS_AUDOUT_WAV` / `CEUS_AUDIO_WAV`), `--lab` headless execution, and `CEUS_NO_AUDIO=1` are unchanged.

## Limits

- Applies only when an SDL playback stream is open (`a->stream != NULL` / `r->stream != NULL`).
- Capped at `250` ms to bound startup latency and memory/watchdog headroom.
- Because the deadline is monotonic, if the host audio thread wakes after `deadline_ns` has already passed, `0` frames of preroll are emitted instead of adding extra latency.
- Preroll prevents startup and post-flush pops/underruns; it does not prevent mid-stream underruns caused by later CPU or shader stalls (tune `CEUS_AUDOUT_QUEUE_MS` for steady-state queue depth).
