#include "remaster.h"
#include "remaster_grass.h"
#include <stdatomic.h>
#include <string.h>

_Static_assert(sizeof(RemasterFrame) == 26 * 16, "RemasterFrame must match std140");

static atomic_bool booted;

_Static_assert(sizeof(RemasterGrass) == 44 * 16, "RemasterGrass must match std140");

void remaster_grass_boot(void) {
    if (remaster_on("water") || remaster_on("grass") || remaster_on("light")) remaster_scene_boot();
}

void remaster_boot(void) {
    remaster_grass_boot();
    atomic_store(&booted, true);
}

bool remaster_frame(RemasterFrame *f) {
    if (!atomic_load(&booted)) return false;
    bool water = remaster_shaders_enabled();
    if (!water && !remaster_on("grass")) return false;
    memset(f, 0, sizeof *f);
    remaster_scene_fill(f);
    if (!water) return false;
    remaster_config_fill(f, (int)f->time[2]);
    remaster_shaders_debug((int)f->look2[2]);
    return true;
}

bool remaster_grass_frame(RemasterGrass *g) {
    if (!atomic_load(&booted) || !remaster_on("grass")) return false;
    memset(g, 0, sizeof *g);
    remaster_grass_scene_fill(g);
    remaster_grass_config_fill(g, (int)g->time[2]);
    return true;
}
