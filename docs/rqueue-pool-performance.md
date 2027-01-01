# Render-Queue Fast Sync and Descriptor Pool Registration Skipping

Two NVN runtime optimizations that reduce CPU synchronization overhead between the game threads and the render thread:

1. **Render-queue lock-free fast sync** (`runtime/nvn/rqueue.c`) — eliminates mutex acquisitions for completed-item sync checks (`rq_wait_item`, `rq_done_seq`, `rq_fence_seq`) and avoids redundant condition-variable wakes (`pthread_cond_signal` / `pthread_cond_broadcast`) while holding the queue mutex.
2. **No-op texture and sampler pool registration skipping** (`runtime/nvn/objects.c`) — skips redundant re-registrations of unchanged texture or sampler descriptors into the same pool slot, avoiding unnecessary render-queue items, texture prefetches, and backend sampler cache invalidations.

Both optimizations are enabled by default and can be toggled individually with environment variables.

---

## Environment Switches

| Variable | Default | Values | Effect |
|---|---|---|---|
| `CEUS_RQ_FAST_SYNC` | `1` | `1` (on), `0` (off) | Enables lock-free fast paths in `rq_wait_item()`, `rq_done_seq()`, and `rq_fence_seq()`, and waiter-gated wake-after-unlock on `cv_work` and `cv_done`. Set to `0` to fall back to always-locked sync and unconditional condition-variable signals. |
| `CEUS_POOL_REG_SKIP_SAME` | `1` | `1` (on), `0` (off) | Skips identical re-registrations in `nvnTexturePoolRegisterTexture`, `nvnTexturePoolRegisterImage`, `nvnSamplerPoolRegisterSampler`, and `nvnSamplerPoolRegisterSamplerBuilder`. Set to `0` to always apply and queue every registration. |
| `CEUS_POOL_REG_LOG` | `0` | `1` (on), `0` (off) | Logs cumulative skipped vs. applied pool registration counts every 4,096 registrations (`[nvn] texture pool regs: ...` / `[nvn] sampler pool regs: ...`). |

All switches are read once on first use during a run.

### Working Example

Run Ceus with pool registration statistics enabled:

```powershell
$env:CEUS_POOL_REG_LOG = "1"
.\build\Ceus.exe --play
```

Disable either optimization for A/B comparison or diagnostics:

```powershell
$env:CEUS_RQ_FAST_SYNC = "0"
$env:CEUS_POOL_REG_SKIP_SAME = "0"
.\build\Ceus.exe --play
```

---

## How They Work

### 1. Render-Queue Lock-Free Fast Sync (`runtime/nvn/rqueue.c`)

- `q_enq`, `q_done`, and `gpu_seq_of[RQ_HIST]` use C11 atomics (`<stdatomic.h>`).
- In the render thread completion path, `gpu_seq_of[q % RQ_HIST]` is stored before publishing `q_done` with `memory_order_release`.
- `rq_wait_item(q)` checks `q_done` with `memory_order_acquire`: when `q > 0` and `done >= q`, it reads `gpu_seq_of[q % RQ_HIST]`, issues an acquire fence, and verifies `q_enq - q < RQ_HIST` so a wrapped ring slot is never read lock-free. If the item is still in flight or the history ring has wrapped past `q`, it falls back to the locked path.
- `rq_done_seq()` and `rq_fence_seq()` read `q_done` / `q_enq` with `memory_order_acquire` without locking when `CEUS_RQ_FAST_SYNC=1`.
- `render_sleeping` and `done_waiters` are maintained strictly under `lock` inside `wait_until()` (and `rq_stop()`), incrementing before wait entry and decrementing on every exit path including `g_rt_unwind`. Both `enqueue()` and the render thread completion loop snapshot whether a wake is needed, unlock `lock`, and only then call `pthread_cond_signal` / `pthread_cond_broadcast`.

### 2. Pool Registration Skipping (`runtime/nvn/objects.c`)

- **Samplers**: Each `NvnSamplerDesc` carries a `registered` flag (in trailing struct padding, keeping `8 + sizeof(NvnSamplerDesc) <= 64`). On `nvnSamplerPoolRegisterSampler` and `nvnSamplerPoolRegisterSamplerBuilder`, if the slot is already `registered` and the first `offsetof(NvnSamplerDesc, backend)` bytes match the incoming descriptor, the call returns immediately without clobbering `backend` or `backend_gen`. On any difference (or on the first registration of a slot, even an all-zero descriptor), only the descriptor bytes are copied, `backend` is cleared to `NULL`, and `registered` is set to `true`.
- **Textures**: Every `NvnTexture` receives a unique monotonic `reg_gen` from `_Atomic uint64_t g_tex_gen` on `nvnTextureInitialize()`. Each texture `NvnDescPool` tracks a `last_reg` shadow array under `g_pool_lock` storing `(tex, reg_gen, has_view, view, registered)` for the latest queued or applied registration per slot, independent of the render thread's `entries` array. Identical re-registrations return early without appending to `g_regs` or queuing `rq_prefetch_texture`.
- **Pointer reuse and pool lifecycle**: Because `reg_gen` is strictly monotonic, destroying a texture and initializing a new one at the exact same host pointer produces a different `reg_gen` and is never wrongly skipped. `pool_entries_forget()` and `nvnTexturePoolFinalize()` also clear matching `last_reg` entries under `g_pool_lock`.

---

## Verification and Microbenchmark

`tools/test_rqueue_pool_perf.c` is a standalone C11 unit test and microbenchmark that links directly against `runtime/nvn/rqueue.c` and `runtime/nvn/objects.c` with minimal backend stubs.

### Build and Run (Windows MSYS2 UCRT64)

```powershell
$env:PATH = "$env:PATH;C:\msys64\ucrt64\bin"
$common = @(
  "-O2", "-D_FILE_OFFSET_BITS=64", "-D_POSIX_THREAD_SAFE_FUNCTIONS",
  "-D_CRT_RAND_S", "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX", "-Iruntime"
)
clang @common -Wall -Wextra -Werror -c tools/test_rqueue_pool_perf.c -o test_rqueue_pool_perf.o
clang @common -Wall -Wextra -Werror -c runtime/nvn/rqueue.c -o rqueue_test.o
clang @common -Wall -Wextra -Wno-unused-parameter -Werror -c runtime/nvn/objects.c -o objects_test.o
clang -O2 test_rqueue_pool_perf.o rqueue_test.o objects_test.o -o test_rqueue_pool_perf.exe -lpthread
.\test_rqueue_pool_perf.exe
Remove-Item -Force test_rqueue_pool_perf.o,rqueue_test.o,objects_test.o,test_rqueue_pool_perf.exe
```

### Example Output

```text
[rq] render thread on (first asked by guest thread 1)
[rqueue] CEUS_RQ_FAST_SYNC=1: stress(100k,4T)=164.30 ms (1643.0 ns/item, fast_waits=6252, drains=96) | burst(100k)=24.14 ms (241.4 ns/item) | done_wait(100k)=0.26 ms (2.6 ns/op) | missed_wakes=0 PASS
[rq] render thread on (first asked by guest thread 1)
[rqueue] CEUS_RQ_FAST_SYNC=0: stress(100k,4T)=150.99 ms (1509.9 ns/item, fast_waits=6252, drains=96) | burst(100k)=27.64 ms (276.4 ns/item) | done_wait(100k)=6.16 ms (61.6 ns/op) | missed_wakes=0 PASS
[rq] render thread on (first asked by guest thread 1)
[nvn] texture 64x64 fmt 0x25 finalized while in 1 texture pool slot(s): emptied
[nvn] texture 64x64 fmt 0x25 finalized while in 1 texture pool slot(s): emptied
[objects] sampler pool registration dedup: PASS
[objects] texture pool registration dedup & reg_gen reuse: PASS
ALL TESTS PASSED
```

What the test verifies:
- **Render queue (`CEUS_RQ_FAST_SYNC=1` and `0`)**: 100,000 items pushed across 4 producer threads interleaved with `rq_wait_item`, `rq_done_seq`, and `rq_drain` with 0 missed wakes and exact `gpu_seq_of` matching; ring wraparound past `RQ_HIST` (4,096); burst throughput and completed-item fast-wait latency.
- **Sampler pool dedup**: First registration (including an all-zero builder) is never skipped; identical re-registrations via both `nvnSamplerPoolRegisterSamplerBuilder` and `nvnSamplerPoolRegisterSampler` preserve `backend` and `backend_gen`; any single-field mutation clears `backend = NULL` and updates the slot.
- **Texture pool dedup**: Identical re-registrations skip `g_regs` queueing and `rq_prefetch_texture`; view additions, view field mutations, texture changes, `reg_gen` pointer reuse, texture finalization, and pool finalization all apply normally.

---

## Limits

- **Ring-buffer history window**: The lock-free fast path in `rq_wait_item(q)` applies only while `q_enq - q < RQ_HIST` (4,096 items). Older item queries fall back to the locked path.
- **Process-lifetime switches**: `CEUS_RQ_FAST_SYNC`, `CEUS_POOL_REG_SKIP_SAME`, and `CEUS_POOL_REG_LOG` are cached on first check and do not change dynamically mid-process.
- **Unmodified `NvnTexture` contents**: Texture registration skipping assumes a live `NvnTexture` registered into the same slot with the same `NvnTextureView` does not need a fresh pool descriptor update or prefetch; texel modifications are tracked separately through memory-pool flush/write notifications.
- **Standalone test scope**: `tools/test_rqueue_pool_perf.c` exercises the real `rqueue.c` and `objects.c` code with stubbed Vulkan/platform backends and does not execute GPU shaders or render frames.
