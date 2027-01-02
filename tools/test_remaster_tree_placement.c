// Exercise both insertion paths without game files.
#include <assert.h>
#include "../runtime/remaster/remaster_tree_generate.c"

int main(void) {
    const Opening *a = &trees[0];
    V p = {a->x, a->y, a->z};
    int x = (int)(p.x * K), z = (int)(p.z * K), center = z * N + x;
    RemasterTreeMember member = {.model = a->kind};
    RemasterTreeField field = {.members = &member, .count = 1, .original = 1};
    State *s = calloc(1, sizeof *s);
    field.heights = malloc(H * H * sizeof(float));
    assert(s && field.heights);
    for (int i = 0; i < H * H; i++)
        field.heights[i] = p.y;
    s->area = a->area;
    s->field = &field;
    // An opening can borrow a batch across a tile boundary.
    s->batches[0] = (Batch){.tile = a->tile, .n = 1};
    s->batches[1] = (Batch){.tile = tile(p), .n = 1};

    // Generic cover (snow or leaves) and grass meshes cannot qualify a site.
    s->cover[center] = s->short_grass[center] = 255;
    assert(!place(s, p, 1, 0));
    openings(s);
    assert(!field.available);
    for (int j = -1; j <= 1; j++)
        for (int i = -1; i <= 1; i++)
            s->grass_only[center + j * N + i] = 192;

    for (int j = -1; j <= 1; j++)
        for (int i = -1; i <= 1; i++) {
            int cell = center + j * N + i;
            s->path[cell] = 40;
            assert(!place(s, p, 1, 0) && !place(s, p, 1, 1));
            openings(s);
            assert(!field.available);
            s->path[cell] = 0;
        }
    s->grass_only[center] = 191;
    assert(!tree_site_clear(s, x, z));
    s->grass_only[center] = 192;
    s->area = 5;
    assert(!tree_site_clear(s, x, z));
    s->area = a->area;
    s->blocked[center] = 1;
    assert(!place(s, p, 1, 0));
    openings(s);
    assert(!field.available);
    s->blocked[center] = 0;
    s->path[center] = 39;
    openings(s);
    assert(field.available == 1);
    assert(place(s, p, 1, 0) && field.available == 2);
    free(field.heights);
    free(s);
    puts("Tree placement checks passed");
}
