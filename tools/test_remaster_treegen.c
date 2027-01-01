// Ordinary trees outside the game. Writes each tree as CVM files for a byte comparison, checks
// them with the game's own reader, audits geometry/bounds/loose twigs, and reports time and size.
// clang -O2 -std=gnu11 -march=x86-64-v3 -ffp-contract=off -Iruntime -Iinclude -o build/test_treegen \
//   tools/test_remaster_treegen.c runtime/remaster/remaster_treegen*.c runtime/remaster/remaster_mesh.c -lm
// build/test_treegen [first seed] [last seed] [folder]
#include "../runtime/remaster/remaster_mesh.h"
#include "../runtime/remaster/remaster_treegen.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void save(const char *dir, const char *kind, int seed, const char *tail, const void *p, size_t n) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s_%d%s.cvm", dir, kind, seed, tail);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(p, 1, n, f) != n || fclose(f)) { perror(path); exit(1); }
}

static bool audit_level(const RemasterLevel *l, const char *kind, int seed, int lod, bool wood_only) {
    const uint16_t *idx = (const uint16_t *)l->index;
    uint32_t total = l->wood + l->core + l->spray;
    for (uint32_t i = 0; i < l->vertices; i++) {
        float v[16];
        memcpy(v, l->vertex + i * CVM_STRIDE, sizeof v);
        for (int j = 0; j < 16; j++) {
            if (!isfinite(v[j])) {
                printf("AUDIT FAIL %s seed %d lod %d: NaN/Inf at vertex %u[%d]\n", kind, seed, lod, i, j);
                return false;
            }
        }
    }
    for (uint32_t i = 0; i < total; i += 3) {
        float a[3], b[3], c[3];
        memcpy(a, l->vertex + idx[i] * CVM_STRIDE, 12);
        memcpy(b, l->vertex + idx[i + 1] * CVM_STRIDE, 12);
        memcpy(c, l->vertex + idx[i + 2] * CVM_STRIDE, 12);
        float ab[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        float ac[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        float cx = ab[1] * ac[2] - ab[2] * ac[1];
        float cy = ab[2] * ac[0] - ab[0] * ac[2];
        float cz = ab[0] * ac[1] - ab[1] * ac[0];
        if (cx * cx + cy * cy + cz * cz < 1e-18f) {
            printf("AUDIT FAIL %s seed %d lod %d: degenerate tri at index %u\n", kind, seed, lod, i);
            return false;
        }
        if (i < l->wood) {
            float e1 = sqrtf(ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2]);
            float e2 = sqrtf(ac[0] * ac[0] + ac[1] * ac[1] + ac[2] * ac[2]);
            float limit = lod == 0 ? 6.f : 18.f;
            if (e1 > limit || e2 > limit) {
                printf("AUDIT FAIL %s seed %d lod %d: oversized wood edge (%.2f, %.2f)\n", kind, seed, lod, e1, e2);
                return false;
            }
        }
    }
    if (lod == 0 && !wood_only) {
        float max_wood_r = 0, max_leaf_r = 0, max_wood_y = -1e9f, max_leaf_y = -1e9f;
        for (uint32_t i = 0; i < l->vertices; i++) {
            float v[16];
            memcpy(v, l->vertex + i * CVM_STRIDE, sizeof v);
            float r = hypotf(v[0], v[2]);
            if (v[15] == 0.f) {
                if (r > max_wood_r) max_wood_r = r;
                if (v[1] > max_wood_y) max_wood_y = v[1];
            } else if (v[15] == 2.f) {
                if (r > max_leaf_r) max_leaf_r = r;
                if (v[1] > max_leaf_y) max_leaf_y = v[1];
            }
        }
        // Regression check: no twig or bare branch tip may poke past the foliage crown envelope.
        if (max_wood_r > max_leaf_r + 0.05f || max_wood_y > max_leaf_y + 0.15f) {
            printf("AUDIT FAIL %s seed %d: wood exceeds foliage (r: %.2f vs %.2f, y: %.2f vs %.2f)\n",
                   kind, seed, max_wood_r, max_leaf_r, max_wood_y, max_leaf_y);
            return false;
        }
    }
    return true;
}

int main(int argc, char **argv) {
    int from = argc > 1 ? atoi(argv[1]) : 1, to = argc > 2 ? atoi(argv[2]) : 30, bad = 0;
    for (int k = 0; k < TREEGEN_KINDS; k++) {
        bool wood_only = treegen_wood_only(k);
        double most = 0, sum = 0, bytes = 0;
        double sum_t0 = 0, sum_t1 = 0, sum_t2 = 0, sum_t3 = 0;
        unsigned triangles = 0;
        for (int seed = from; seed <= to; seed++) {
            struct timespec a, b;
            TreegenResult r;
            timespec_get(&a, TIME_UTC);
            bool ok = treegen_make(k, seed, &r);
            timespec_get(&b, TIME_UTC);
            double ms = (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) * 1e-6;
            RemasterMesh m, s;
            bool leaf_ok = wood_only ? (r.anchors == 0 && r.crowns == 0) : (r.anchors > 0 && r.crowns > 0);
            if (!ok || !remaster_mesh_read(&m, r.model, r.model_size) || !remaster_mesh_read(&s, r.shadow, r.shadow_size) ||
                m.count != 4 || s.count != 3 || !leaf_ok) {
                printf("BAD %s seed %d\n", treegen_names[k], seed);
                bad++;
                treegen_free(&r);
                continue;
            }
            if (wood_only && m.lod[0].spray != 0) {
                printf("AUDIT FAIL %s seed %d: wood_only has leaf tris\n", treegen_names[k], seed);
                bad++;
            }
            double max_r = k == TREEGEN_STUMP ? 2.5 : k == TREEGEN_POLE ? 3.5 : k == TREEGEN_BARE ? 4.5 : k == TREEGEN_OAK ? 21.0 : 18.0;
            double max_h = k == TREEGEN_STUMP ? 2.0 : k == TREEGEN_POLE ? 13.0 : k == TREEGEN_BARE ? 12.5 : 30.0;
            if (!(r.reach > 0 && r.reach <= max_r && r.top > 0 && r.top <= max_h)) {
                printf("AUDIT FAIL %s seed %d: bounds reach=%.2f top=%.2f\n", treegen_names[k], seed, r.reach, r.top);
                bad++;
            }
            for (unsigned l = 0; l < m.count; l++)
                if (!audit_level(&m.lod[l], treegen_names[k], seed, (int)l, wood_only)) bad++;
            for (unsigned l = 0; l < s.count; l++)
                if (!audit_level(&s.lod[l], treegen_names[k], seed, (int)l + 10, wood_only)) bad++;
            unsigned n0 = (m.lod[0].wood + m.lod[0].core + m.lod[0].spray) / 3;
            unsigned n1 = (m.lod[1].wood + m.lod[1].core + m.lod[1].spray) / 3;
            unsigned n2 = (m.lod[2].wood + m.lod[2].core + m.lod[2].spray) / 3;
            unsigned n3 = (m.lod[3].wood + m.lod[3].core + m.lod[3].spray) / 3;
            if (n0 > triangles) triangles = n0;
            sum_t0 += n0; sum_t1 += n1; sum_t2 += n2; sum_t3 += n3;
            sum += ms;
            if (ms > most) most = ms;
            bytes += r.model_size + r.shadow_size;
            if (argc > 3) {
                save(argv[3], treegen_names[k], seed, "", r.model, r.model_size);
                save(argv[3], treegen_names[k], seed, "_shadow", r.shadow, r.shadow_size);
            }
            if (argc > 4) printf("  %s %d age %.2f reach %.2f top %.2f\n", treegen_names[k], seed, r.age, r.reach, r.top);
            treegen_free(&r);
        }
        int n = to - from + 1;
        printf("%-9s %3d trees, mean %4.1f ms, %.2f MB, mean tris %5.0f/%4.0f/%4.0f/%3.0f (max %u)\n",
               treegen_names[k], n, sum / n, bytes / n / 1048576, sum_t0 / n, sum_t1 / n, sum_t2 / n, sum_t3 / n, triangles);
    }
    return bad != 0;
}
