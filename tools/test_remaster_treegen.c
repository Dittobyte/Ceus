// Ordinary trees outside the game. Writes each tree as CVM files for a byte comparison, checks
// them with the game's own reader, and reports time and size.
// clang -O2 -std=gnu11 -march=x86-64-v3 -ffp-contract=off -Iruntime -Iinclude -o build/test_treegen \
//   tools/test_remaster_treegen.c runtime/remaster/remaster_treegen*.c runtime/remaster/remaster_mesh.c -lm
// build/test_treegen <first seed> <last seed> [folder]
#include "../runtime/remaster/remaster_mesh.h"
#include "../runtime/remaster/remaster_treegen.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static void save(const char *dir, const char *kind, int seed, const char *tail, const void *p, size_t n) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s_%d%s.cvm", dir, kind, seed, tail);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(p, 1, n, f) != n || fclose(f)) { perror(path); exit(1); }
}
int main(int argc, char **argv) {
    int from = argc > 1 ? atoi(argv[1]) : 1, to = argc > 2 ? atoi(argv[2]) : 12, bad = 0;
    for (int k = 0; k < TREEGEN_KINDS; k++) {
        double most = 0, sum = 0, bytes = 0;
        unsigned triangles = 0;
        for (int seed = from; seed <= to; seed++) {
            struct timespec a, b;
            TreegenResult r;
            timespec_get(&a, TIME_UTC);
            bool ok = treegen_make(k, seed, &r);
            timespec_get(&b, TIME_UTC);
            double ms = (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) * 1e-6;
            RemasterMesh m, s;
            if (!ok || !remaster_mesh_read(&m, r.model, r.model_size) || !remaster_mesh_read(&s, r.shadow, r.shadow_size) ||
                m.count != 4 || s.count != 3 || !r.anchors || !r.crowns) {
                printf("BAD %s seed %d\n", treegen_names[k], seed);
                bad++;
                continue;
            }
            unsigned n = (m.lod[0].wood + m.lod[0].core + m.lod[0].spray) / 3;
            if (n > triangles) triangles = n;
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
        printf("%-9s %d trees, mean %.1f ms, longest %.1f ms, %.2f MB each, at most %u triangles\n",
               treegen_names[k], n, sum / n, most, bytes / n / 1048576, triangles);
    }
    return bad != 0;
}
