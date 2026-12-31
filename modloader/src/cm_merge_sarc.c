// SARC archives (the screens' .arc files): merged entry by entry, by name. A file inside which several mods changed is merged again as
// a file of its own kind.
#include "cm_merge_int.h"

enum { MAX_DEPTH = 4, MAX_ALIGN = 4096 };

typedef struct {
    const char *name;                      // "" where the archive has only the hash
    uint32_t len, hash;
    CmBlob data;
    uint64_t at, align;                    // in its archive's file; what its place is a multiple of
    CmInput *from;                         // the mods' versions
    int n_from, m;
    bool added;
} Entry;
typedef struct { Entry *v; int n; uint32_t mul; } Sarc;

static uint32_t name_hash(const char *s, uint32_t n, uint32_t mul) {
    uint32_t h = 0;
    for (uint32_t i = 0; i < n; i++) h = h * mul + (uint32_t)(int8_t)s[i];
    return h;
}
static const char *ending(const Entry *e, uint32_t *n) {
    uint32_t i = e->len;
    while (i && e->name[i - 1] != '.' && e->name[i - 1] != '/') i--;
    if (!i || e->name[i - 1] == '/') i = e->len;
    *n = e->len - i;
    return e->name + i;
}

static bool sarc_read(Cm *c, CmBlob b, Sarc *out) {
    if (b.size < 0x20 || memcmp(b.data, "SARC", 4) || cm_r16(b.data + 4) != 0x14 || cm_r16(b.data + 6) != 0xFEFF
        || memcmp(b.data + 0x14, "SFAT", 4) || cm_r16(b.data + 0x18) != 12) return false;
    const uint32_t n = cm_r16(b.data + 0x1A), start = cm_r32(b.data + 0xC);
    const uint64_t names = 0x20 + 16ull * n + 8;
    if (!cm_has(b, 0, names) || memcmp(b.data + names - 8, "SFNT", 4) || start < names || start > b.size) return false;
    *out = (Sarc){cm_alloc(c, sizeof(Entry) * (uint64_t)n), (int)n, cm_r32(b.data + 0x1C)};
    uint64_t budget = b.size * 4;                            // (a damaged file may use the same bytes for every entry)
    CmMap least;                                            // file ending -> the least alignment seen
    cm_map_init(c, &least, 16);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *p = b.data + 0x20 + 16 * i;
        Entry *e = &out->v[i];
        const uint32_t attr = cm_r32(p + 4), from = cm_r32(p + 8), to = cm_r32(p + 12);
        e->hash = cm_r32(p);
        e->name = "";
        if (attr >> 24) {
            const uint64_t at = names + (attr & 0xFFFFFF) * 4ull;
            const uint8_t *end = at < start ? memchr(b.data + at, 0, (size_t)(start - at < 1024 ? start - at : 1024)) : NULL;
            if (!end) return false;
            e->name = (const char *)b.data + at;
            e->len = (uint32_t)(end - (b.data + at));
        }
        if (from > to || !cm_has(b, start, to) || to - from > budget) return false;
        budget -= to - from;
        e->data = (CmBlob){b.data + start + from, to - from};
        e->at = (uint64_t)start + from;
        e->align = MAX_ALIGN;
        while (e->align > 4 && e->at % e->align) e->align /= 2;
        uint32_t k;
        const char *type = ending(e, &k);
        const int seen = cm_map_get(&least, type, k, 0);
        if (seen < 0 || (uint64_t)seen > e->align) cm_map_put(c, &least, type, k, 0, (int)e->align);
    }
    // The archive doesn't say how its files are aligned (textures need 4096): all files with one ending get what they all have
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k;
        const char *type = ending(&out->v[i], &k);
        out->v[i].align = (uint64_t)cm_map_get(&least, type, k, 0);
    }
    return true;
}
bool cm_sarc_valid(Cm *c, const char *path, CmBlob b) { Sarc s; (void)path; return c->depth < MAX_DEPTH && sarc_read(c, b, &s); }

// What happens in a file inside is told as part of the archive
typedef struct { Cm *c; const char *name; } Inner;
static void inner_conflict(void *user, const CmConflict *x) {
    const Inner *i = user;
    cm_conflict(i->c, !strcmp(x->what, "the whole file") ? i->name : cm_fmt(i->c, "%s: %s", i->name, x->what), x->winner, x->loser);
}
static void inner_note(void *user, const char *mod, const char *text) {
    const Inner *i = user;
    cm_note(i->c, mod, "%s: %s", i->name, text);
}

static int by_place(const void *a, const void *b) {
    const Entry *x = *(Entry *const *)a, *y = *(Entry *const *)b;
    if (x->added != y->added) return x->added - y->added;
    if (x->at != y->at && !x->added) return x->at < y->at ? -1 : 1;
    return x < y ? -1 : x > y;
}
static int by_hash(const void *a, const void *b) {
    const Entry *x = *(Entry *const *)a, *y = *(Entry *const *)b;
    if (x->hash != y->hash) return x->hash < y->hash ? -1 : 1;
    return strcmp(x->name, y->name);
}

void cm_sarc_merge(Cm *c, CmBlob *out) {
    Sarc s;
    if (!sarc_read(c, c->base, &s)) return;
    int cap = s.n;
    CmMap names;
    cm_map_init(c, &names, (uint32_t)s.n);
    for (int i = 0; i < s.n; i++) cm_map_put(c, &names, s.v[i].name, s.v[i].len, s.v[i].len ? 0 : s.v[i].hash, i);
    for (int m = 0; m < c->n; m++) {
        Sarc x;
        if (!sarc_read(c, c->in[m].data, &x)) continue;
        for (int i = 0; i < x.n; i++) {
            const Entry *e = &x.v[i];
            int at = cm_map_get(&names, e->name, e->len, e->len ? 0 : e->hash);
            if (at < 0) {
                if (s.n >= 65535) break;
                if (s.n == cap) {
                    Entry *grown = cm_alloc(c, sizeof(Entry) * (uint64_t)(cap = cap * 2 + 16));
                    if (s.n) memcpy(grown, s.v, sizeof(Entry) * (size_t)s.n);
                    s.v = grown;
                }
                s.v[s.n] = *e;
                s.v[s.n].added = true;
                s.v[s.n].data = (CmBlob){0};
                if (e->len) s.v[s.n].hash = name_hash(e->name, e->len, s.mul);
                cm_map_put(c, &names, e->name, e->len, e->len ? 0 : e->hash, at = s.n++);
            }
            Entry *t = &s.v[at];
            if (!t->added && t->data.size == e->data.size && !memcmp(t->data.data, e->data.data, (size_t)e->data.size)) continue;
            if (t->n_from == t->m) {
                CmInput *grown = cm_alloc(c, sizeof *grown * (uint64_t)(t->m = t->m * 2 + 2));
                if (t->n_from) memcpy(grown, t->from, sizeof *grown * (size_t)t->n_from);
                t->from = grown;
            }
            t->from[t->n_from++] = (CmInput){c->in[m].mod, CM_FILE, e->data};
        }
    }
    for (int i = 0; i < s.n; i++) {
        Entry *e = &s.v[i];
        if (!e->n_from) continue;
        if (e->n_from == 1 && !c->base_by) { e->data = e->from[0].data; continue; }
        if (c->base_by && !e->added) {                       // the first mod's archive is the base: its file is one of the versions
            CmInput *all = cm_alloc(c, sizeof *all * (uint64_t)(e->n_from + 1));
            all[0] = (CmInput){c->base_by, CM_FILE, e->data};
            memcpy(all + 1, e->from, sizeof *all * (size_t)e->n_from);
            e->from = all;
            e->n_from++;
            e->data = (CmBlob){0};
        }
        Inner inner = {c, e->len ? e->name : cm_fmt(c, "file %08X", e->hash)};
        const CmHost host = {.user = &inner, .conflict = inner_conflict, .note = inner_note};
        uint8_t *data;
        uint64_t size;
        const int r = cm_merge_depth(inner.name, e->data, e->from, e->n_from, &host, c->depth + 1, &data, &size);
        if (r == CM_NO_MEMORY) longjmp(c->oom, 1);
        if (r != CM_OK) { e->data = e->from[e->n_from - 1].data; continue; }
        CmBuf keep = {0};
        cm_put(c, &keep, data, size);                        // (out of memory here loses `data`, nothing worse)
        free(data);
        e->data = (CmBlob){keep.p, keep.n};
    }

    Entry **list = cm_alloc(c, sizeof *list * (uint64_t)s.n);
    for (int i = 0; i < s.n; i++) list[i] = &s.v[i];
    // the tables: sorted by hash (the game searches them that way), then the names
    qsort(list, (size_t)s.n, sizeof *list, by_hash);
    CmBuf o = {0};
    cm_put(c, &o, c->base.data, 0x20);
    cm_w16(o.p + 0x1A, (uint16_t)s.n);
    cm_put(c, &o, NULL, 16ull * (uint64_t)s.n);
    cm_put(c, &o, (const uint8_t[]){'S', 'F', 'N', 'T', 8, 0, 0, 0}, 8);
    const uint64_t names_at = o.n;
    uint64_t align = MAX_ALIGN;                              // the data's start, like the original's; each file is aligned by itself
    while (align > 4 && cm_r32(c->base.data + 0xC) % align) align /= 2;
    for (int i = 0; i < s.n; i++) {
        const Entry *e = list[i];
        uint8_t *p = o.p + 0x20 + 16 * (uint64_t)i;
        cm_w32(p, e->hash);
        if (!e->len) continue;
        cm_w32(p + 4, 0x01000000u | (uint32_t)((o.n - names_at) / 4));
        cm_put(c, &o, e->name, e->len + 1ull);
        cm_align(c, &o, 4);
    }
    cm_align(c, &o, align);
    const uint64_t start = o.n;
    cm_w32(o.p + 0xC, (uint32_t)start);
    for (int i = 0; i < s.n; i++) list[i]->m = i;            // its line in the table
    qsort(list, (size_t)s.n, sizeof *list, by_place);        // the data stays in the order it had
    for (int i = 0; i < s.n; i++) {
        const Entry *e = list[i];
        cm_align(c, &o, e->align);
        uint8_t *p = o.p + 0x20 + 16 * (uint64_t)e->m;
        cm_w32(p + 8, (uint32_t)(o.n - start));
        cm_w32(p + 12, (uint32_t)(o.n - start + e->data.size));
        cm_put(c, &o, e->data.data, e->data.size);
        if (o.n > UINT32_MAX) return;                        // (over 4 GB: can't be; the original stays)
    }
    cm_w32(o.p + 8, (uint32_t)o.n);
    *out = (CmBlob){o.p, o.n};
}
