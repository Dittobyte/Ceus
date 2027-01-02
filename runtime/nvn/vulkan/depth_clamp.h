// Which draws get Vulkan's depth clamp (nvnCommandBufferSetDepthClamp). Kept apart from exec.c for tools/test_depth_clamp.c.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// The game's terrain, drawn twice from the same vertices: first its blurry base with its depth, then the detailed
// ground over it (depth GEQUAL, no depth write) with a vertex shader of its own. Both shaders compute the same
// position, but a triangle that reaches behind the camera is cut at the near plane, and the two passes' cut triangles
// came out a few depth ulps apart (seen on an RTX card): the detailed ground failed its test there and the base showed
// as a hard-edged, stippled patch that flickered as a low camera moved (dialogues). The game asks for the clamp in
// both passes: with it there is no near plane to cut at and the depths are equal.
enum { GROUND_BASE_VS, GROUND_DETAIL_VS };
static const uint64_t k_ground_vs[] = {0xe6f7f877dca5216eull, 0x651822e5b9f9a715ull};

static inline bool depth_clamp_ground(uint64_t vs_hash) {
    return vs_hash == k_ground_vs[GROUND_BASE_VS] || vs_hash == k_ground_vs[GROUND_DETAIL_VS];
}

// asked: the game's state. In passes without colour or without depth, and onto a square depth target (shadow maps),
// always honoured; in a colour pass with depth only for the ground (exec.c says why not for everything)
static inline bool depth_clamp_wanted(bool asked, bool color, bool depth, bool square_depth, bool ground) {
    return asked && (!color || !depth || square_depth || ground);
}
