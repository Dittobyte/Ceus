#include "remaster_flowers.h"
#include <string.h>

typedef struct {
    uint64_t full, base;
    uint32_t indices;
    unsigned main, shadow;
    const char *model;
    uint64_t vertices;
} Flower;

// A texture can occur on unrelated World, prop and Detail geometry.
// Only accept known Detail pairs and the corresponding part index count.
static const Flower flowers[] = {
    {0x801d364c659cb028ull, 0x1fd6e820f8448273ull,  312, 488, 11, "plants_flower04", 0},
    {0x12f8df37a8f48064ull, 0xdbbcffc6e35f97e8ull,  600, 488, 11, "plants_area01_detailset03_01", 0},
    {0xb205fa10f0073adbull, 0x2e0511b97ca1893full,  147, 488, 11, "plants_area01_detailset03_02", 0},
    {0xc25dd13d831c8844ull, 0x301b3d26bcaac3baull,  438, 488, 11, "plants_area01_detailset01_01", 0},
    {0xdd782ea15b2bbdfdull, 0x61415e000cc7a88eull,  420, 488, 11, "plants_area01_detailset01_02", 0},
    {0xf69aa5c90837aa31ull, 0x3cbc9aee5974fab6ull, 1035, 880, 23, "plants_flower03", 0},
    {0x36e0789bf2cc7e39ull, 0x4cc59d68c3cb867full,  852, 922, 23, "plants_gardenflower03", 0},
    {0xb5268bb78ddd6a79ull, 0x80e610a60eb4ad73ull,    6,  71,  0, "plants_grass05_01_alb", 0},
    {0x8188236d181e42a7ull, 0xad98c711eb570652ull,    6,  71,  0, "plants_area01_grass04_01_alb", 0},
    {0xbf13b4df3efcf325ull, 0x4e4d73d8ddd34f3eull,  516, 880,  0, "plants_area01_detailset02_02", 0},
    {0x039ce52825601a5cull, 0xca17be197b2bfd80ull,  576, 880,  0, "plants_area01_detailset02_01", 0},
    {0x32477cfd40b0ed9bull, 0x7e860eeea7b6ebeaull,  336, 488,  0, "plants_area01_detailset04", 0},
    {0x6ba528fe2b89d6ebull, 0x9b815285155a797dull,   12, 148,  0, "plants_flower05_a", 0xd03b432ee255620dull},
    {0x6ba528fe2b89d6ebull, 0x9b815285155a797dull,   12, 148,  0, "plants_flower05_b", 0x49bde1c49392cec7ull},
    {0xefc0a9427a35180bull, 0x6d4c6579aebd9a70ull,  150, 880,  0, "plants_wildflower04", 0},
    {0x04f741695fe9f82dull, 0xdbba098a05e5438full,    6,  71,  0, "plants_area02_gimmick_grass01_alb", 0},
    {0xb8ccea57be80642bull, 0x88708f3d76a0f598ull,    6,  71,  0, "plants_area02_gimmick_grass02_alb", 0},
    {0xcef193ea4db89bdfull, 0xece938a63921cb77ull,   24, 506,  0, "plants_area04_flower04", 0},
    {0x9234002969dbd0a1ull, 0x926d4d2b287ef0c4ull,  336, 198,  0, "plants_area02_grass04", 0},
    {0xc72f6d7b406557daull, 0x4e836da8f83ff7abull, 1380, 922,  0, "plants_area02_grass06", 0},
    {0xde98aed73e66872cull, 0xc700b8240b52f329ull,    6,  71,  0, "plants_area02_detail02_alb", 0},
    {0xa1721cb191869997ull, 0x5e43852456c30286ull,    6,  71,  0, "plants_area02_detail04_alb", 0},
    {0xb964f52713aad4cfull, 0x262989535fbde912ull,    6,  71,  0, "plants_area02_detail07_alb", 0},
    {0x7c43a2093e293c9cull, 0x680ab5541665d73full,  546, 488,  0, "plants_area04_grass01", 0},
    {0x18f100a1e1fd987full, 0x113e6fe4a04f701bull,  846, 506,  0, "plants_area03_grass02", 0},
    {0x48e1af53f931c7a0ull, 0x6f39635f726fa561ull,  732, 488,  0, "plants_area03_grass07", 0},
    {0x86fc1669fea49b14ull, 0xc4bdd8d4b0f3f911ull,  897, 488,  0, "plants_area03_grass08", 0},
    {0xd081be31bfcb93dfull, 0x7822f93572457d36ull,    6,  71,  0, "plants_area03_detail02_alb", 0},
    {0x18f100a1e1fd987full, 0x113e6fe4a04f701bull,  390, 506,  0, "plants_area03_grass04", 0},
    {0xbaf2c1e9026ee583ull, 0xf44ed8a74af52fe0ull,  576, 506,  0, "plants_area03_grass03", 0},
    {0xcef193ea4db89bdfull, 0xece938a63921cb77ull,  477, 488,  0, "plants_area04_flower03", 0},
    {0x4f03e9eca757f6f6ull, 0x3734d42f1fc420b2ull,   72, 488,  0, "plants_area04_flower01", 0xa3fef96dedc75e1full},
    {0x4f03e9eca757f6f6ull, 0x3734d42f1fc420b2ull,   72, 488,  0, "plants_area04_flower02", 0xca99af01ca12daa0ull},
    {0x6adf1d54e7383d1aull, 0xba0892e19399d8c1ull,  609, 922,  0, "plants_area04_grass02", 0},
    {0x23ae5319c22ce669ull, 0x0d5941a0532c6a65ull,  654, 488,  0, "plants_area05_grass04", 0},
    {0x52d223632410bfd1ull, 0x1ac8eed4fd1003a1ull,   12, 136,  0, "plants_grass02", 0},
    {0x97ed132a5d41e3abull, 0xe372f6d3927a0d28ull,   27, 136,  0, "plants_grass03", 0},
    {0xc6023d83dd894015ull, 0xc086937414e2a000ull,   12, 136,  0, "plants_grass01", 0},
};

static unsigned program(uint64_t vs, uint64_t fs, bool shadow) {
    if (shadow) {
        if (fs != 0xc8a1458b195c2276ull) return 0;
        if (vs == 0x6608f1abb699fcd7ull) return 11;
        if (vs == 0x0e6062c3f6563cf7ull) return 23;
        return 0;
    }
    switch (vs) {
    case 0xe7d8948b8b9e3d6eull: return fs == 0x6486f3dc56da1d5cull ? 136 : 0;
    case 0x00fd547f658f9c0cull: return fs == 0xbced07138e86a17dull ? 71 : 0;
    case 0xc024659366a197aaull:
        if (fs == 0x950e8ee659dadf0eull) return 148;
        if (fs == 0xe0e5f39764c9b90bull) return 198;
        break;
    case 0xa7e73766063e39b8ull:
        if (fs == 0x950e8ee659dadf0eull) return 488;
        if (fs == 0x247db4338312dd9aull) return 506;
        break;
    case 0x39b744f7310ac3c5ull:
        if (fs == 0x950e8ee659dadf0eull) return 880;
        if (fs == 0xe0e5f39764c9b90bull) return 922;
        break;
    }
    return 0;
}

bool remaster_flower_candidate(uint64_t vs, uint64_t fs, uint32_t indices, bool *shadow) {
    bool depth = fs == 0xc8a1458b195c2276ull;
    unsigned key = program(vs, fs, depth);
    if (!key) return false;
    for (size_t i = 0; i < sizeof flowers / sizeof flowers[0]; ++i) {
        const Flower *f = &flowers[i];
        if ((depth ? f->shadow : f->main) == key && indices == f->indices) {
            if (shadow) *shadow = depth;
            return true;
        }
    }
    return false;
}

const char *remaster_flower_match(uint64_t vs, uint64_t fs, uint64_t albedo, uint32_t indices, bool shadow,
                                  uint64_t vertices) {
    unsigned key = program(vs, fs, shadow);
    if (!key || !albedo) return NULL;
    for (size_t i = 0; i < sizeof flowers / sizeof flowers[0]; ++i) {
        const Flower *f = &flowers[i];
        if ((shadow ? f->shadow : f->main) == key && indices == f->indices &&
            (!f->vertices || f->vertices == vertices) && (albedo == f->full || albedo == f->base)) return f->model;
    }
    return NULL;
}

void remaster_flower_frame(RemasterVegetation *v) {
    // 300 cycles per 8192-second clock period keep all wave harmonics continuous.
    v->look[0][3] = v->time[0] * (300.f * 6.283185307f / 8192.f);
    memset(v->look[1], 0, sizeof v->look[1]);
    memset(v->look[2], 0, sizeof v->look[2]);
}

void remaster_flower_wind(RemasterVegetation *v, const RemasterGrass *g) {
    // Reading the existing snapshot avoids advancing the grass clock twice.
    if (!g || !g->time[3] || g->time[2] != v->time[2]) return;
    v->look[0][0] = g->wind[0];
    v->look[0][1] = ((int)g->debug[1] & (1 << 7)) ? g->wind[1] : 0;
    v->look[0][2] = g->wind[3];
    v->look[0][3] = g->blade_shade[3];
    if ((int)g->debug[1] & (1 << 8)) {
        memcpy(v->look[1], g->body[0], sizeof v->look[1]);
        memcpy(v->look[2], g->trail[0], sizeof v->look[2]);
    }
}
