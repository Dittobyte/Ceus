# Texture Upload, VRAM Budget & RomFS Performance Switches

Ceus includes targeted CPU/GPU streaming optimizations and RomFS startup diagnostics for smoother open-world loading, lower VRAM pressure on 3–4 GB discrete GPUs, and faster multi-threaded file reads.

## Environment Variables (`CEUS_`)

| Variable | Default | Purpose |
|---|---|---|
| `CEUS_TEX_ASTC_MT` | `1` | Offloads CPU ASTC LDR texture decoding (used on desktop GPUs without native Vulkan ASTC support) onto the multi-threaded texture unpack pool (`CEUS_TEX_UNPACK_THREADS`) with per-worker reusable scratch buffers. Set `0` to decode ASTC textures synchronously on the render thread. |
| `CEUS_VK_TEX_BUDGET` | auto | Keeps texture image allocations within the Vulkan video-memory budget (`VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT`), spilling excess textures cleanly into system RAM instead of failing with `VK_ERROR_OUT_OF_DEVICE_MEMORY`. Auto-enabled on integrated GPUs with largest device-local heap `< 1 GB` **and** discrete GPUs with largest device-local heap `<= 4 GB` (e.g. GTX 1060 3 GB, GTX 1650 4 GB). Set `0` to force off or `1` to force on for any GPU. |
| `CEUS_FS_PARALLEL_READ` | `1` | Enables lock-free-I/O parallel RomFS reads using exclusive-lease file descriptor cache slots (`g_base_fds` / `g_ov_fds`) and exact gap-only zeroing in `base_pread` (skipping redundant `memset(0)` on covered regions). Set `0` to revert to the legacy mutex-serialized read + full-buffer `memset` path. |

## How Each Optimization Works

### 1. Multi-Threaded ASTC Decode Offload (`CEUS_TEX_ASTC_MT`)
- **File**: `runtime/nvn/vulkan/textures.c`
- On desktop GPUs without native ASTC hardware support (NVIDIA, AMD, Intel Arc), ASTC textures are deswizzled and decoded to RGBA8 on the CPU before upload.
- When `CEUS_TEX_ASTC_MT=1` and `CEUS_TEX_UNPACK_THREADS > 0`, unpatched ASTC mip/layer uploads are enqueued onto `up_q` and executed in parallel by `vk_tex_unpack_finish()` right before the Vulkan upload command buffer is submitted.
- Each worker (and the render thread) reuses two heap scratch buffers capped at **16 MiB** each: one for deswizzled 16-byte ASTC blocks and one for decoded RGBA8 texels in cached RAM. Decoding into cached RAM followed by a single sequential `memcpy` avoids slow uncached/write-combined writes directly into the Vulkan transient staging ring. Allocations larger than 16 MiB fall back to a one-shot `malloc`/`free`.
- The worker pool wakes for ASTC batches as soon as `up_n >= 2` and `up_astc_bytes >= 64 KiB` (or total queued bytes `>= 2 MiB`).

### 2. Low-VRAM Discrete GPU Texture Budget Guard (`CEUS_VK_TEX_BUDGET`)
- **File**: `runtime/nvn/vulkan/textures.c`
- Previously, `VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT` was only auto-enabled for integrated GPUs with a device-local heap under 1 GB.
- Discrete GPUs with a largest device-local heap `<= 4 GB` now also auto-enable budget enforcement and log:
  ```text
  [vk] textures kept within the video memory budget (low-VRAM discrete GPU <= 4 GB; largest device-local heap 4096 MB): the rest in system memory
  ```
- If every heap is over budget and `vmaCreateImage` fails with `VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT`, Ceus retries once without the flag before falling back to an RGBA8 image, so allocations that can still spill to system RAM are never artificially rejected.

### 3. RomFS `dir_hash` Root Validation & Diagnostics
- **Files**: `runtime/services/romfs_check.h`, `runtime/services/fs.c`
- During `rom_index()`, Ceus reads the RomFS directory hash table (`dir_hash`) and runs `romfs_check_root_dir_hash()` to verify that the root directory entry (offset `0`, `parent == 0`, `name_len == 0`) is reachable from bucket `0x075bcd15 % nbuckets` via the `hash_next` chain (with bounds checks and a 65,536-step cycle limit).
- If the root directory is unreachable, Ceus logs an actionable error immediately at startup:
  ```text
  [fs] ERROR: RomFS directory hash table is damaged (root unreachable; bucket=<N> first=0x<HEX>) — re-import the game with base + 1.1.1 update
  ```
- `rom_index()` also logs the active RomFS source (`romfs/` folder vs `romfs.bin`), overlay count (`ov_n`), patch count (`npatches`), and `dir_hash` validation status (`ok` or `DAMAGED`):
  ```text
  [fs] romfs index: 12345 files (source=romfs/, ov_n=0, npatches=0, dir_hash=ok)
  ```

### 4. Parallel RomFS Reads & Gap-Only Zeroing (`CEUS_FS_PARALLEL_READ`)
- **Files**: `runtime/services/fs.c`, `runtime/services/romfs_check.h`
- Each cached FD slot in `g_base_fds[32]` and `g_ov_fds[64]` carries an `in_use` exclusive lease flag. A reader acquires a slot under the mutex, releases the mutex before calling `open()`/`close()`/`pread()`, and decrements `in_use` afterward.
- LRU eviction only considers idle slots (`in_use == 0`). If all cached slots (or the slot for the same file) are busy, a reader opens an uncached temporary FD, performs `pread()`, and closes it on release. Using distinct OS file handles per concurrent read guarantees thread safety and avoids Windows kernel serialization on shared synchronous `HANDLE`s.
- In `base_pread()`, `RomfsGapCursor` tracks covered intervals (header, file slices, tables) in ascending order and zeroes only uncovered alignment/EOF gaps instead of `memset(dst, 0, n)` across the entire destination buffer.

## Working Examples

```powershell
# Default (all optimizations enabled):
.\build\Ceus.exe

# Force single-threaded ASTC decode and serialized RomFS reads for A/B testing:
$env:CEUS_TEX_ASTC_MT = "0"
$env:CEUS_FS_PARALLEL_READ = "0"
.\build\Ceus.exe

# Override VRAM texture budget guard on any GPU:
$env:CEUS_VK_TEX_BUDGET = "1"   # force enable
$env:CEUS_VK_TEX_BUDGET = "0"   # force disable
```

## Verification Test & Microbenchmark

`tools/test_romfs_perf.c` is a standalone C11 test suite and throughput benchmark covering `romfs_check_root_dir_hash` (valid chains, empty bucket, cycles, out-of-bounds offsets, zero buckets), gap-only zeroing equivalence against `memset(0)`, and a 4-thread × 16-file concurrent positional read stress test (including concurrent reads of the same file) with CRC32 verification.

```powershell
$env:PATH += ";C:\msys64\ucrt64\bin"
clang -std=c11 -O2 -Wall -Wextra -Werror tools/test_romfs_perf.c -o test_romfs_perf.exe -lpthread
.\test_romfs_perf.exe
Remove-Item test_romfs_perf.exe
```

Example output:

```text
[PASS] test_dir_hash_validation
[PASS] test_gap_only_zeroing (9 cases byte-for-byte identical)
[PASS] test_mt_parallel_reads (4 threads x 2500 reads across 16 files, 333.4 MiB/pass, 0 CRC mismatches)
       I/O throughput — serialized: 8144.3 MiB/s | parallel exclusive-lease: 30403.1 MiB/s (3.73x)
ALL TESTS PASSED
```

## Limits

- `CEUS_TEX_ASTC_MT` only offloads unpatched ASTC uploads when `CEUS_TEX_UNPACK_THREADS > 0`; textures patched via `texpatch_apply()` still decode synchronously on the render thread (using the cached-RAM scratch buffer).
- Per-worker ASTC scratch buffers are capped at 16 MiB each; textures exceeding 16 MiB allocate and free a temporary buffer per upload.
- `romfs_check_root_dir_hash` checks reachability of the root directory entry (offset `0`) and detects broken or cyclic root chains, but does not perform a full checksum of every file or subdirectory entry in the RomFS image.
- `CEUS_FS_PARALLEL_READ` applies to unpacked `romfs/` folder reads and overlay file reads; legacy single-file `romfs.bin` reads (`g_base_fd >= 0`) already bypass `g_base_lock` and `memset`.
