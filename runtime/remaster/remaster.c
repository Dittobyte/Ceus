#include "remaster.h"
#include "remaster_grass.h"
#include <stdatomic.h>
#include <string.h>

_Static_assert(sizeof(RemasterFrame) == 26 * 16, "RemasterFrame must match std140");

static atomic_bool booted;

_Static_assert(sizeof(RemasterGrass) == 78 * 16, "RemasterGrass must match std140");

void remaster_grass_boot(void) {
    // Always arm scene hooks so toggling remaster / light / water / trees / grass / ground / particles works live.
    remaster_scene_boot();
}

void remaster_boot(void) {
    remaster_grass_boot();
    atomic_store(&booted, true);
}

bool remaster_frame(RemasterFrame *f) {
    if (!atomic_load(&booted)) return false;
    bool water = remaster_shaders_enabled();
    if (!water && !remaster_on("grass") && !remaster_on("trees") && !remaster_on("flowers") && !remaster_on("particles") && !remaster_on("ground")) return false;
    memset(f, 0, sizeof *f);
    remaster_scene_fill(f);
    if (!water) return false;
    remaster_config_fill(f, (int)f->time[2]);
    remaster_shaders_debug((int)f->look2[2]);
    return true;
}

bool remaster_grass_frame(RemasterGrass *g) {
    bool grass = remaster_on("grass"), ground = remaster_on("ground");
    if (!atomic_load(&booted) || (!grass && !ground)) return false;
    memset(g, 0, sizeof *g);
    remaster_grass_scene_fill(g);
    remaster_grass_config_fill(g, (int)g->time[2]);
    if (!grass) g->sunny[3] = 1.0f;
    g->variation[3] = ground ? 1.0f : 0.0f;
    return true;
}
