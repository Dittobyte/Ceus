# GPU Compute ASTC Texture Decoding (`CEUS_VK_ASTC`)

Desktop GPUs (NVIDIA, AMD, and Intel discrete cards) do not expose native Vulkan `VK_FORMAT_ASTC_*` sampling, so ASTC LDR textures uploaded by the game are decoded to `RGBA8` (`VK_FORMAT_R8G8B8A8_UNORM` or `VK_FORMAT_R8G8B8A8_SRGB`).

By default (`CEUS_VK_ASTC=auto`), Ceus offloads ASTC LDR block decoding to a Vulkan compute shader (`runtime/nvn/vulkan/astc_decode_spv.h`, driven by `runtime/nvn/vulkan/vk_astc.c`). Raw 16-byte ASTC blocks are deswizzled into the transient upload ring on the worker pool (`up_q`), decoded on the GPU into a bounded 32 MiB device-local `RGBA8` scratch buffer, and copied into the destination `VkImage` mip/layer via `vkCmdCopyBufferToImage`. Because the compute shader writes to a storage buffer rather than a storage image, both sRGB and UNORM `RGBA8` textures work without `VK_IMAGE_USAGE_STORAGE_BIT` or `MUTABLE_FORMAT`.

## Environment Variable

```powershell
$env:CEUS_VK_ASTC = "auto"   # auto | gpu | cpu | check
```

| Value | Behavior |
|---|---|
| `auto` *(default)* | Uses GPU compute ASTC decode when the compute pipeline and 32 MiB device-local scratch buffer initialize cleanly, the block footprint is one of the 14 standard 2D ASTC sizes, the mip is unpatched, and its decoded `RGBA8` size fits within the 32 MiB per-dispatch scratch cap. Falls back seamlessly to the multi-threaded CPU decoder (`CEUS_TEX_ASTC_MT`) otherwise. |
| `gpu` | Same as `auto`; logs and falls back to CPU if GPU compute pipeline or scratch buffer initialization fails. |
| `cpu` | Disables GPU compute ASTC decoding completely and uses the multi-threaded CPU unpack path (`runtime/nvn/astc.c`, controlled by `CEUS_TEX_ASTC_MT` and `CEUS_TEX_UNPACK_THREADS`). |
| `check` | Validation/testing mode. Decodes every eligible ASTC mip on both the GPU and CPU (`astc_decode_ldr`), flushes and reads back the GPU output through a host-cached readback buffer, and logs any byte mismatch with coordinates and RGBA values. **Slow — for verification only.** |

Any unrecognized value logs a warning and falls back to `auto`.

## Bounded Scratch Budget & Synchronization

- **Scratch size**: Fixed 32 MiB (`VK_ASTC_SCRATCH_BYTES`) device-local `VkBuffer` allocated lazily via VMA on first ASTC upload, and freed on reboot/shutdown (`vk_astc_shutdown()`).
- **Per-batch bump & wraparound**: Multiple ASTC mips/layers uploaded in the same upload command buffer share the 32 MiB scratch buffer via a 16-byte-aligned bump offset. If a new mip does not fit in the remaining space, a `TRANSFER / TRANSFER_READ -> COMPUTE_SHADER / SHADER_STORAGE_WRITE` buffer barrier is emitted and the offset resets to `0`.
- **Per-dispatch barrier**: Each compute dispatch is followed by a `COMPUTE_SHADER / SHADER_STORAGE_WRITE -> TRANSFER / TRANSFER_READ` buffer barrier before `rec_CmdCopyBufferToImage`.
- **Worker synchronization**: Raw ASTC block deswizzling runs in `up_q` and completes in `vk_tex_unpack_finish()` before `vk_submit_extra()` submits the upload command buffer. `vk_astc_reset_batch()` resets the scratch bump offset at each upload batch boundary.

## Fallback Conditions

Ceus automatically falls back to the CPU ASTC path (`CEUS_TEX_ASTC_MT`) for:

- Patched UI textures (`b->tp > 0 && layer == 0`), where `texpatch_apply` edits decoded/linearized data on the CPU.
- Any single mip whose decoded `RGBA8` size exceeds 32 MiB (for example, `4096x4096` = 64 MiB).
- Non-standard block footprints (outside the 14 standard 2D ASTC sizes: `4x4`, `5x4`, `5x5`, `6x5`, `6x6`, `8x5`, `8x6`, `8x8`, `10x5`, `10x6`, `10x8`, `10x10`, `12x10`, `12x12`).
- Devices where compute pipeline or scratch buffer creation fails.

## Unit Test

Build and run the standalone C11 unit test (`tools/test_vk_astc.c`):

```powershell
$env:PATH = "$env:PATH;C:\msys64\ucrt64\bin"
clang -std=c11 -O2 -Wall -Wextra -Werror -Iruntime tools/test_vk_astc.c runtime/nvn/astc.c -o test_vk_astc.exe
.\test_vk_astc.exe
Remove-Item test_vk_astc.exe
```

Expected output:

```text
test_vk_astc: 338 passed, 0 failed
```

The test verifies `CEUS_VK_ASTC` mode parsing, `astc_decode_spv.h` SPIR-V header validity, all 14 standard 2D ASTC footprints, workgroup dispatch and overflow-safe scratch allocation/wraparound math, and the CPU `astc_decode_ldr` reference decoder on a solid-color 4×4 void-extent block.

## Limits

- Supports 2D ASTC LDR footprints only (matches NVN ASTC formats used by the game).
- Single mips larger than 32 MiB `RGBA8` are not split across dispatches; they fall back to the CPU decoder.
- `CEUS_VK_ASTC=check` flushes the GPU queue on every ASTC mip upload and is intended only for correctness verification.
