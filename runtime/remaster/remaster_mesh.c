#include "remaster_mesh.h"
#include <math.h>
#include <string.h>

_Static_assert(sizeof(RemasterVegetation) == 73 * 16, "Vegetation block must match std140");

bool remaster_mesh_read(RemasterMesh *out, const void *data, size_t size) {
    if (!out) return false;
    *out = (RemasterMesh){0};
    if (!data || size < 16 || size > 32u * 1024 * 1024 || memcmp(data, "CVM1", 4)) return false;
    RemasterMesh m = {0};
    const uint8_t *p = data;
    uint32_t h[4];
    memcpy(h, p, 16);
    if (!h[1] || h[1] > CVM_LEVELS || h[2] != CVM_STRIDE || h[3]) return false;
    m.count = h[1];
    p += 16;
    size -= 16;
    for (unsigned j = 0; j < m.count; ++j) {
        if (size < 16) return false;
        memcpy(h, p, 16);
        p += 16;
        size -= 16;
        uint64_t n = (uint64_t)h[1] + h[2] + h[3];
        if (!h[0] || h[0] > UINT16_MAX || !n || h[1] % 3 || h[2] % 3 || h[3] % 3 ||
            h[0] * CVM_STRIDE + 2 * n > size) return false;
        RemasterLevel *l = &m.lod[j];
        *l = (RemasterLevel){h[0], h[1], h[2], h[3], p, p + h[0] * CVM_STRIDE};
        for (uint32_t i = 0; i < h[0]; ++i) {
            float v[16];
            memcpy(v, p, sizeof v);
            for (int k = 0; k < 16; ++k) if (!isfinite(v[k]) || fabsf(v[k]) > 65536) return false;
            if (v[15] != 0 && v[15] != 1 && v[15] != 2) return false;
            p += CVM_STRIDE;
        }
        for (uint32_t i = 0; i < n; ++i) {
            uint16_t index;
            memcpy(&index, p, 2);
            if (index >= h[0]) return false;
            float role;
            memcpy(&role, l->vertex + CVM_STRIDE * index + 60, 4);
            if (role != (i < h[1] ? 0 : i < h[1] + h[2] ? 1 : 2)) return false;
            p += 2;
        }
        size -= h[0] * CVM_STRIDE + n * 2;
    }
    if (size) return false;
    *out = m;
    return true;
}

bool remaster_split(RemasterBatch *out, const void *matrices, uint32_t n, const float eye[3],
                    unsigned levels, bool shadow, const float steps[4]) {
    if (!out || !matrices || !eye || !levels || levels > CVM_LEVELS || !n || n > CVM_MAX_WORLD) return false;
    if (!steps || !(steps[3] >= 0 && steps[3] <= .5f)) return false;
    float fraction = shadow ? 0 : steps[3] * .5f;
    for (int i = 0; i < 3; ++i)
        if (!(steps[i] > 0 && steps[i] <= 1000) ||
            (i && steps[i-1] * (1 + fraction) >= steps[i] * (1 - fraction))) return false;
    const uint8_t *src = matrices;
    uint8_t level[CVM_MAX_WORLD];
    float blend[CVM_MAX_WORLD];
    memset(out->count, 0, sizeof out->count);
    for (uint32_t i = 0; i < n; ++i) {
        float m[16];
        memcpy(m, src + 64 * i, 64);
        for (int j = 0; j < 16; ++j) if (!isfinite(m[j]) || fabsf(m[j]) > 65536) return false;
        if (fabsf(m[3]) + fabsf(m[7]) + fabsf(m[11]) + fabsf(m[15] - 1) > .001f) return false;
        float x = m[12] - eye[0], y = m[13] - eye[1], z = m[14] - eye[2];
        float d = sqrtf(x*x + y*y + z*z);
        if (!isfinite(d)) return false;
        unsigned k = 0;
        while (k + 1 < levels && d >= steps[k] * (1 + fraction)) ++k;
        float t = 0;
        if (fraction && k + 1 < levels && d > steps[k] * (1 - fraction)) {
            t = (d - steps[k]) / (2 * steps[k] * fraction) + .5f;
            if (t >= 1) { ++k; t = 0; }
        }
        level[i] = (uint8_t)k;
        blend[i] = t > 0 ? t : 0;
        ++out->count[k];
        if (blend[i] > 0) ++out->count[k + 1];
    }
    uint32_t next[CVM_LEVELS], total = 0;
    for (unsigned k = 0; k < CVM_LEVELS; ++k) {
        out->first[k] = next[k] = total;
        total += out->count[k];
    }
    for (uint32_t i = 0; i < n; ++i) {
        for (int b = 0; b <= (blend[i] > 0); ++b) {
            float *m = out->world[next[level[i] + b]++];
            memcpy(m, src + 64 * i, 64);
            m[3] = b ? blend[i] : -blend[i];
        }
    }
    return true;
}

unsigned remaster_detail_lod(const float eye[3], const void *record, unsigned levels) {
    float p[2];
    memcpy(p, record, sizeof p);
    float x = p[0] - eye[0], z = p[1] - eye[2], d2 = x*x + z*z;
    return levels > 2 && d2 >= 324 ? 2 : levels > 1 && d2 >= 64 ? 1 : 0;
}

enum { COLOUR = 7, SHADOW = 7 << 3, MAIN_DEPTH = 7 << 6, MAIN_VIEW = COLOUR | MAIN_DEPTH };

void remaster_warm_frame(RemasterWarmup *w, bool active, bool tree) {
    if (!active) { *w = (RemasterWarmup){0}; return; }
    // A distant card and its near parts need not occur in the same frame.
    // Keep successful roles warm until a pipeline miss invalidates them.
    w->built = (w->built | w->seen) & ~w->waiting;
    unsigned camera = w->known & MAIN_VIEW, shadow = w->known & SHADOW;
    unsigned colour = camera & COLOUR;
    // Near and medium trees split wood and crown. A far card covers both.
    bool complete = tree ? ((colour & 3u) == 3u || colour == 4u) : colour != 0;
    if (complete && (w->built & camera) == camera)
        w->ready |= camera;
    if ((w->built & shadow) == shadow &&
        (!tree || shadow == (4u << 3) || (shadow & (3u << 3)) == (3u << 3)))
        w->ready |= shadow;
    w->seen = w->waiting = 0;
}

bool remaster_warm_draw(RemasterWarmup *w, unsigned part, unsigned pass, bool compiled) {
    if (part > 2 || pass > 2) return false;
    unsigned role = 1u << (part + 3*pass), group = pass == 1 ? SHADOW : MAIN_VIEW;
    if (!compiled || !(w->known & role)) w->ready &= ~group;
    w->known |= role;
    w->seen |= role;
    if (!compiled) w->waiting |= role;
    return (w->ready & role) != 0;
}
