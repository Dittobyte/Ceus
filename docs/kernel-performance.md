# Kernel & Synchronization Performance

Ceus implements five runtime optimizations in its Horizon kernel layer (`runtime/kernel.h`, `runtime/kernel.c`) and host platform timing layer (`runtime/platform.h`, `runtime/platform/windows.c`) to reduce lock contention, eliminate spurious thread wakeups, remove diagnostic hot-path overhead, and tighten sleep precision.

## Environment Switches

| Variable | Default | Range / Values | Purpose |
|---|---|---|---|
| `CEUS_TARGETED_SYNC_WAKE` | `1` | `0` or `1` | Wake only `WaitSynchronization` threads whose watched handles match the signaled object (or became invalid) instead of broadcasting to all sync waiters. |
| `CEUS_DEFERRED_WAKE` | `1` | `0` or `1` | Collect condition-variable wake targets in a stack-allocated batch under `g_klock` and call `pthread_cond_signal` after `pthread_mutex_unlock(&g_klock)` to avoid lock convoys. |
| `CEUS_KSPIN_US` | `20` (`>= 6` CPUs), `0` (`< 6` CPUs) | `0`–`500` (µs, clamped) | Per-thread adaptive spin-before-sleep budget for `ArbitrateLock` pre-queue polling and `block_current` waitlist waits. Automatically disabled when `plat_cpu_count() < 6`, in lab clock mode (`g_lab_clock != NULL`), or when set to `0`. |
| `CEUS_KTRACE` | `0` | `0` or `1` | Opt-in lock-free ring buffer tracing mutex and condition-variable SVCs for `[hang]` dumps. Off by default so hot sync paths incur zero QPC/`__ATOMIC_SEQ_CST` overhead. |
| `CEUS_PRECISE_SLEEP` | `1` | `0` or `1` | Enables EWMA timer-lateness compensation in `plat_sleep_until_ns` (Windows) and routes `svcSleepThread` through `plat_sleep_until_ns` in cancellable `<= 50 ms` slices instead of `nanosleep`. |

## How Each Optimization Works

### 1. Targeted `WaitSynchronization` Wakes (`CEUS_TARGETED_SYNC_WAKE`)
When a guest thread enters `svcWaitSynchronization` with `count <= 16`, Ceus caches the resolved `KObject *` pointers in `KThread::sync_objs[16]` under `g_klock`. When `kernel_signal_locked` signals an object `o`, it only wakes a waiter if:
- `t->sync_count > 16`, or
- `o` matches any `t->sync_objs[i]`, or
- any handle in `t->sync_handles` no longer resolves to `t->sync_objs[i]` (ensuring closed handles still wake for `R_INVALID_HANDLE`).

Setting `CEUS_TARGETED_SYNC_WAKE=0` reverts to waking every thread on `g_syncwaiters`.

### 2. Deferred Wake-After-Unlock (`CEUS_DEFERRED_WAKE`)
Signaling a `pthread_cond_t` while still holding `g_klock` can wake the target thread only for it to immediately block trying to re-acquire `g_klock` (a lock convoy). Ceus collects up to 32 `pthread_cond_t *` targets into a stack-allocated `WakeBatch` while holding `g_klock` (overflowing targets signal immediately) and flushes them after `pthread_mutex_unlock(&g_klock)`.

Applied across `svcArbitrateUnlock` (`mutex_release_wb`), `svcSignalProcessWideKey`, `svcSignalToAddress` (`arbiter_wake`), `svcSignalEvent`, `svcCancelSynchronization`, and thread exit (`thread_main`). External callers of `kernel_signal(KObject *)` that hold `g_klock` continue to signal immediately. Because `KThread` structs are only freed in `kernel_reset()` after all guest threads are joined, post-unlock signaling is lifetime-safe.

### 3. Adaptive Spin-Before-Sleep (`CEUS_KSPIN_US`)
- **`plat_pause()`** (`runtime/platform.h`): emits `__builtin_ia32_pause()` on x86/x64, `yield` on AArch64, and `YieldProcessor()` on other Windows targets.
- **Per-thread adaptive budget**: each `KThread` starts with `spin_ns = kspin_max_ns()`. On a spin hit, `spin_ns` doubles up to `kspin_max_ns()` (or resets to `kspin_max_ns()` if it was `0`). On a spin miss, `spin_ns` halves down to `0` (dropping to `0` below 1 µs) and probes once every 32 misses so idle worker threads stay at 0% CPU burn.
- **`svcArbitrateLock` pre-queue spin**: before acquiring `g_klock`, polls the mutex word with `__ATOMIC_RELAXED` and `plat_pause()`. If the word changes away from `owner | WAITERS_BIT`, returns `R_OK` immediately without touching `g_klock`.
- **`block_current` spin-before-sleep**: after adding the thread to `g_waitlist`, temporarily unlocks `g_klock` and polls `t->wait_kind` (`__ATOMIC_ACQUIRE` paired with `__ATOMIC_RELEASE` in wakers) up to `min(budget, remaining_timeout)`. Before sleeping, it re-acquires `g_klock` and re-checks `t->wait_kind != WAIT_NONE` so no wakeup can be lost.

### 4. Opt-In Kernel Sync Trace (`CEUS_KTRACE`)
`ktrace_on` now defaults to `0`. All `rdw()` (`__ATOMIC_SEQ_CST`), `kt_timed_key()`, and `kt()` calls in `svcArbitrateLock`, `svcArbitrateUnlock`, `svcWaitProcessWideKey`, and `svcSignalProcessWideKey` are guarded behind `if (__builtin_expect(ktrace_on > 0, 0))`. Set `CEUS_KTRACE=1` when diagnosing a synchronization hang to populate the `[hang]` kernel trace ring buffer.

### 5. Precise Sleep & EWMA Timer Lateness (`CEUS_PRECISE_SLEEP`)
- **Windows (`runtime/platform/windows.c`)**: `plat_sleep_until_ns` tracks an atomic exponentially weighted moving average (`g_timer_late_ns`, initialized to `450000` ns) of high-resolution waitable-timer wakeup overshoot. Samples in `[0, 2000000)` ns update `late = late + (got - late) / 16` (clamped to `[0, 2000000]`). The waitable timer sleeps for `left - (late + 50000)` ns, and the final spin remainder is capped at `<= 200000` ns using `plat_pause()`. Setting `CEUS_PRECISE_SLEEP=0` restores the previous fixed 100 µs lead.
- **Guest `svcSleepThread` (`runtime/kernel.c`)**: sleeps via `plat_sleep_until_ns` in `<= 50 ms` slices (preserving `g_rt_unwind` / lab abort checks and `ns <= 0` yield semantics) instead of `nanosleep`.

## Working Example

Run Ceus with default optimizations enabled (all 5 active on 6+ core CPUs):
```powershell
.\build\Ceus.exe
```

Disable spinning and enable kernel sync tracing for hang diagnostics:
```powershell
$env:CEUS_KSPIN_US = "0"
$env:CEUS_KTRACE = "1"
.\build\Ceus.exe
```

## Verification Test & Benchmark

`tools/test_kernel_perf.c` verifies all five optimizations and measures targeted-wake speedup, contended mutex speedup, CV timeout stress, idle spin decay, `CEUS_KTRACE` gating, and `plat_sleep_until_ns` / `svcSleepThread` precision.

### Build and Run (Windows MSYS2 UCRT64)
```powershell
$env:PATH = "$env:PATH;C:\msys64\ucrt64\bin"
clang -std=gnu11 -O2 -Wall -Wextra -Werror -D_FILE_OFFSET_BITS=64 -D_POSIX_THREAD_SAFE_FUNCTIONS `
  -D_CRT_RAND_S -DWIN32_LEAN_AND_MEAN -DNOMINMAX -Iruntime `
  -c tools/test_kernel_perf.c -o test_kernel_perf.o
clang -O2 -Wall -Wextra -D_FILE_OFFSET_BITS=64 -D_POSIX_THREAD_SAFE_FUNCTIONS `
  -D_CRT_RAND_S -DWIN32_LEAN_AND_MEAN -DNOMINMAX -Iruntime `
  -c runtime/platform/windows.c -o test_windows.o
clang test_kernel_perf.o test_windows.o -lwinmm -lpsapi -lgdi32 -lpthread -o test_kernel_perf.exe
.\test_kernel_perf.exe
```

### Example Output
```text
[PASS] targeted WaitSynchronization (20000 signals, 16 threads): targeted=69.76 ms (spurious=0), broadcast=541.30 ms (spurious=299884), speedup=7.76x
[PASS] contended mutex (4 threads x 40000 iters): spin20=15.02 ms, spin0=564.16 ms (37.55x); CV stress (4000 items, 0 lost wakes); idle spin decay -> 0 ns
[PASS] CEUS_KTRACE: default=0 (0 entries), CEUS_KTRACE=1 opt-in (1 entry)
[PASS] plat_sleep_until_ns precision (CEUS_PRECISE_SLEEP=1, cpus=16):
  sleep  200 us (40 samples): p50=  0.0 us, p95=   0.1 us, max=   2.2 us
  sleep 1000 us (40 samples): p50= 16.9 us, p95= 268.6 us, max= 375.2 us
  sleep 4000 us (25 samples): p50= 12.6 us, p95=  96.8 us, max= 105.3 us
  svcSleepThread(1000 us): actual=1023.7 us
ALL KERNEL PERF TESTS PASSED
```

## Limits & Caveats

- **Targeted sync cache size**: `KThread::sync_objs` caches up to 16 handles. `WaitSynchronization` calls with `count > 16` fall back to waking on any signal (safe, slightly less selective).
- **External `kernel_signal` callers**: HLE services that call `kernel_signal(KObject *)` while holding `g_klock` still signal immediately under `g_klock`; only kernel-internal paths use `WakeBatch`.
- **Spinning on low-core machines**: `CEUS_KSPIN_US` is automatically forced to `0` when `plat_cpu_count() < 6` to prevent spin-waiters from starving lock holders on 2–4 core CPUs.
- **Sleep precision under heavy host load**: Windows scheduler preemption can still cause occasional tail overshoot spikes (`p95`/`max`) beyond the EWMA estimate; the 200 µs spin cap prevents excessive CPU burn when OS timer jitter spikes.
- **Linux `plat_sleep_until_ns`**: `runtime/platform/linux.c` already uses `clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, ...)` directly and does not require Windows waitable-timer lateness compensation.
