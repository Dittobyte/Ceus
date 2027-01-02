// Which draws get the depth clamp (runtime/nvn/vulkan/depth_clamp.h, docs/depth-clamp.md):
//   clang -std=gnu11 -Wall -Wextra -Werror -Iruntime tools/test_depth_clamp.c -o build/test_depth_clamp && build/test_depth_clamp
#include <stdio.h>
#include "nvn/vulkan/depth_clamp.h"

static int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)

// a draw onto the screen: colour and a depth target that is not square
static bool screen(uint64_t vs, bool asked) { return depth_clamp_wanted(asked, true, true, false, depth_clamp_ground(vs)); }

int main(void) {
    // the terrain's base and its detailed ground: both or neither, or their depths differ near the camera
    CHECK(screen(0xe6f7f877dca5216eull, true));
    CHECK(screen(0x651822e5b9f9a715ull, true));
    CHECK(!screen(0xe6f7f877dca5216eull, false));
    CHECK(!screen(0x651822e5b9f9a715ull, false));
    // any other mesh on the screen keeps its near clipping (one behind the camera would spread across the picture)
    CHECK(!screen(0xdbf848f4d642d46aull, true));
    CHECK(!screen(0, true));
    // shadow maps (depth only, or square beside a colour target) and the UI (no depth): as the game asks
    CHECK(depth_clamp_wanted(true, false, true, false, false));
    CHECK(depth_clamp_wanted(true, true, true, true, false));
    CHECK(depth_clamp_wanted(true, true, false, false, false));
    CHECK(!depth_clamp_wanted(false, false, true, true, true));
    puts(fails ? "depth clamp: FAILED" : "depth clamp: ok");
    return fails != 0;
}
