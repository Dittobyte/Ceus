#include "remaster_ground.h"
#include "../paths.h"
#include "../rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t block_bytes(uint32_t format) {
    switch (format) {
    case REMASTER_GROUND_FMT_BC7_SRGB:
    case REMASTER_GROUND_FMT_BC5_UNORM: return 16;
    case REMASTER_GROUND_FMT_BC4_UNORM: return 8;
    default: return 0;
    }
}

size_t remaster_ground_expected_bytes(const RemasterGroundHeader *h) {
    if (!h || memcmp(h->magic, "CGT1", 4) != 0) return 0;
    uint32_t bpb = block_bytes(h->format);
    if (!bpb || !h->width || !h->height || !h->layers || !h->levels) return 0;
    if (h->width > 4096 || h->height > 4096 || h->layers > REMASTER_GROUND_MAX_LAYERS || h->levels > 13) return 0;
    size_t per_layer = 0;
    for (uint32_t lv = 0; lv < h->levels; lv++) {
        uint32_t lw = h->width >> lv ? h->width >> lv : 1;
        uint32_t lh = h->height >> lv ? h->height >> lv : 1;
        per_layer += (size_t)((lw + 3) / 4) * ((lh + 3) / 4) * bpb;
    }
    return per_layer * h->layers;
}

static FILE *open_ground_file(const char *name) {
    char path[1200], rel[256], dev_rel[256];
    const char *root = getenv("CEUS_REMASTER_DIR");
    if (root && *root) {
        if (snprintf(path, sizeof path, "%s/ground/%s", root, name) < (int)sizeof path) {
            FILE *f = fopen(path, "rb");
            if (f) return f;
        }
        if (snprintf(path, sizeof path, "%s/%s", root, name) < (int)sizeof path) {
            FILE *f = fopen(path, "rb");
            if (f) return f;
        }
    }
    snprintf(rel, sizeof rel, "ground/%s", name);
    snprintf(dev_rel, sizeof dev_rel, "runtime/remaster/ground/%s", name);
    if (rt_resource(rel, dev_rel, path, sizeof path)) return fopen(path, "rb");
    snprintf(dev_rel, sizeof dev_rel, "../runtime/remaster/ground/%s", name);
    if (rt_resource(NULL, dev_rel, path, sizeof path)) return fopen(path, "rb");
    return NULL;
}

bool remaster_ground_load(const char *name, RemasterGroundHeader *hdr, void **out_data, size_t *out_bytes) {
    if (!name || !hdr || !out_data || !out_bytes) return false;
    *out_data = NULL;
    *out_bytes = 0;
    FILE *f = open_ground_file(name);
    if (!f) return false;
    if (fread(hdr, 1, sizeof *hdr, f) != sizeof *hdr || memcmp(hdr->magic, "CGT1", 4) != 0) {
        fclose(f);
        return false;
    }
    size_t want = remaster_ground_expected_bytes(hdr);
    if (!want) {
        fclose(f);
        return false;
    }
    void *buf = malloc(want);
    if (!buf) {
        fclose(f);
        return false;
    }
    if (fread(buf, 1, want, f) != want || fgetc(f) != EOF || ferror(f)) {
        free(buf);
        fclose(f);
        LOG("[remaster] ground/%s: size mismatch\n", name);
        return false;
    }
    fclose(f);
    *out_data = buf;
    *out_bytes = want;
    return true;
}

// Deferred standard material variant used by ground_rock12_gray_01.
bool remaster_rock_pair(uint64_t vs, uint64_t fs) {
    return vs == 0xdbf848f4d642d46aull && fs == 0x783993cba1089371ull;
}

// Albedo texture fingerprints (all mip levels and mip 0) for single-layer gray boulders
// (ground_rock12/13/14/16_gray_01_alb).
bool remaster_rock_texture(uint64_t hash) {
    switch (hash) {
    case 0xa3a3731a86c47d66ull: case 0x4ac2806366e3c6a5ull:  // ground_rock12_gray_01_alb
    case 0xef28caacc198e820ull: case 0x12624892c8068019ull:  // ground_rock13_gray_01_alb
    case 0xf43c79cf3fe15491ull: case 0x0194969125b3fc7eull:  // ground_rock14_gray_01_alb
    case 0xec2813e2eec49f67ull: case 0x3ff0fe3139f13064ull:  // ground_rock16_gray_01_alb
        return true;
    default:
        return false;
    }
}

// Runtime toggle for canopy fallen-leaf carpet under trees. Enabled by default
// when remaster_ground is on; set CEUS_LEAF_CARPET=0 for exact 0 contribution.
bool remaster_leaf_carpet_enabled(void) {
    const char *s = getenv("CEUS_LEAF_CARPET");
    if (!s || !*s) return true;
    if (!strcmp(s, "0") || !strcmp(s, "false") || !strcmp(s, "FALSE") ||
        !strcmp(s, "off") || !strcmp(s, "OFF")) return false;
    return true;
}

// Runtime toggle for sculpted cliffs, faceted boulder planes, and mossy boulder
// accents. Enabled by default when remaster_ground is on; set CEUS_CLIFF_SCULPT=0
// to disable without changing the RemasterGrass std140 UBO layout.
bool remaster_cliff_sculpt_enabled(void) {
    const char *s = getenv("CEUS_CLIFF_SCULPT");
    if (!s || !*s) return true;
    if (!strcmp(s, "0") || !strcmp(s, "false") || !strcmp(s, "FALSE") ||
        !strcmp(s, "off") || !strcmp(s, "OFF")) return false;
    return true;
}

// Encodes both remaster_ground and CEUS_CLIFF_SCULPT into grass.variation.w:
//   0.00f -> ground textures off
//   0.75f -> ground textures on, cliff sculpting off (CEUS_CLIFF_SCULPT=0)
//   1.00f -> ground textures on, cliff sculpting on  (default)
float remaster_ground_shader_flag(bool ground_enabled) {
    if (!ground_enabled) return 0.0f;
    return remaster_cliff_sculpt_enabled() ? 1.0f : 0.75f;
}

// Verified ecological mossy boulder accent models (walk-through low CVM1 clusters).
static const char *const boulder_moss_models[3] = {
    "boulder_moss_0",
    "boulder_moss_1",
    "boulder_moss_2",
};

const char *remaster_boulder_moss_model(int variant) {
    if (variant < 0 || variant >= 3) return NULL;
    return boulder_moss_models[variant];
}

bool remaster_boulder_moss_name(const char *name) {
    if (!name) return false;
    for (int i = 0; i < 3; i++) {
        if (!strcmp(name, boulder_moss_models[i])) return true;
    }
    return false;
}
