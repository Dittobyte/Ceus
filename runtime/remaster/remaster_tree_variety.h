// Which seeded tree stands at each place, and the thread that grows the trees of a kind.
// No Vulkan here. See docs/remaster/tree-generator.md.
#pragma once
#include "remaster_tree_density.h"
#include "remaster_treegen.h"

enum { TREE_VARIANTS = 12 };

// The seeded kind that replaces a tree model of the game, or -1.
int remaster_variety_kind(const char *model);

// At boot, from the placements of one area (0 to 5). Returns false and keeps no table on bad data.
bool remaster_variety_places(int area, const RemasterTreeField *field);
void remaster_variety_clear(void);
unsigned remaster_variety_kinds(int area);  // bit per kind that stands in the area, 0 if unknown

float remaster_variety_reach(int kind, int variant);  // furthest leaf from the foot, metres

typedef struct { uint8_t variant; float scale, sink; } RemasterTreePick;
// Puts the chosen tree where the game's tree stood. sink: deeper on a slope, so no root hangs free.
static inline void remaster_variety_move(float world[16], RemasterTreePick pick) {
    for (int i = 0; i < 12; i++) if (i % 4 < 3) world[i] *= pick.scale;
    world[13] -= pick.sink;
}
// world: the game's own instance matrices. The same place always gets the same answer.
void remaster_variety_pick(int area, int kind, const float (*world)[16], unsigned n, RemasterTreePick *out);

// Any thread. Enable or disable background tree growth when areas open.
void remaster_variety_enable(bool on);
bool remaster_variety_enabled(void);

// Any thread. Grow the 12 trees of these kinds on a thread of their own. Asking twice is free.
void remaster_variety_want(unsigned kinds);
void remaster_variety_want_area(int area);
// One thread. The grown trees of a kind once they are complete (the caller owns their models
// from then on), or NULL. `failed` tells that the kind stays with the game's own trees.
TreegenResult *remaster_variety_take(int kind, bool *failed);
void remaster_variety_forget(int kind);  // after take: the kind can be wanted again

// Render thread (vegetation.inc). The tree that stands at this place, or NULL while its kind is
// not ready. world is scaled like the drawn tree. Only leaf sources are valid, not the models.
const TreegenResult *remaster_tree_seeded(const char *model, float world[16]);
