// Legacy ABI shims called by already-generated game code (tools/ceus_patches.py).
// Pacing, mode and counters live in runtime/frame_rate.c.
#include "../hle.h"
#include "../nvn/pace.h"

// Keep the ABI used by previously generated game code.
bool g_za_frame_hook = true;  // handheld sizing and native GPU counters
uint32_t rt_frame_steps(uint32_t interval) { return interval; }
int32_t rt_za_frame_cfg(int32_t cfg) { return cfg; }
bool rt_ceus_is_60fps(void) { return false; }

// Game time handed out (slot 0: once per game frame), for pace_report's speed check
_Atomic uint64_t g_game_time_ns, g_game_frames;
_Atomic uint64_t g_fg_presents;  // (runtime/nvn/vulkan/device.c: frame generation's in-between frames shown)
uint64_t rt_ceus_frame_dt_ns(uint32_t slot, uint64_t default_ns) {
    (void)default_ns;
    const uint64_t dt = CEUS_FRAME_NS;
    if (slot == 0) g_game_time_ns += dt, g_game_frames++;
    return dt;
}
