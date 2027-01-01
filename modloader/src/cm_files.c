// The list of game files the mods change. For each path: every mod's whole file, patch result and changes file in load order,
// then Ceus's own layers. One whole file and nothing else is served as it is on the disk; anything more is merged here, when
// the list is made (the game reads its file table once, so every size has to be known then).
//
// Files inside packs (.gfpak): a pack names its entries by the hash of their path. An entry with the unpacked size 0 makes the
// game open the loose file at that path instead, so a mod's file is served loose and its entry in each pack that has it gets
// size 0 (cm_merge_pack). The pack stays as it is on the disk: what the game reads from it is put together from ranges.
#include "cm_files.h"

#include <ctype.h>

#include "cm_merge.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#define MAX_MERGE (256u << 20)  // larger whole files are never read into memory: the last one wins
#define PACK_INDEX "bin/archive/archive_contents.bin"

typedef struct {
    const char *id, *name;  // the mod's (a layer: id NULL)
    int kind;               // CM_FILE, CM_CHANGES
    int order;              // place in the load order
    char *host;
    uint64_t size;
} Source;

typedef struct Entry {
    char *path;
    Source *src;            // load order
    int n;
    int game;               // the game's file of that path, -1: none
    int pack0, npacks;      // or the packs it is in: g_where[pack0 ...]
    enum { TO_DO, BUSY, DONE } state;
    bool dropped;           // nothing usable: the game keeps what it has
    bool *alive;            // [n]: source participated in final output
    bool *broken;           // [n]: source could not be read or was rejected
    CmFileOwner owner;      // finalized ownership metadata for this entry
    char *owner_name_copy;  // owned copy of layer name when owner.from_layer
    // the result: one of these
    const char *host;
    uint8_t *mem;
    CmPack *pack;
    void **open;            // a merged pack's sources, open files: [0] unused, [i] src[i - 1]
    uint64_t size;
} Entry;

static MtLoader *L;
static const CmHostApi *H;
static void *U;

static Entry *g_entries;
static int g_n;
static CmFile *g_list;     // what the game gets: the entries that aren't dropped
static CmFileOwner *g_owners;
static Entry **g_list_entry;
static int g_nlist;
static CmModFileStats *g_mod_stats;
static int g_nmod_stats;
static CmClash *g_clashes;
static int g_nclash;

static int *g_by_path;     // the game's files, sorted by path without regard to case
static int g_ngame;
typedef struct { uint64_t hash; int pack; } Where;  // pack: the game's file
static Where *g_where;     // every entry of every pack, sorted by hash
static int g_nwhere;
static bool g_where_done;

static char *g_orig_path;  // the last original read by path, for patches
static uint8_t *g_orig;
static uint64_t g_orig_size;

void cm_files_init(MtLoader *loader, const CmHostApi *host) { L = loader, H = host, U = host->backend->user; }

// ------------------------------------------------------------------ files on the disk, read at any place from any thread
#ifdef _WIN32
static void *disk_open(const char *path) {
    wchar_t w[2048];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 2048)) return NULL;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    return h == INVALID_HANDLE_VALUE ? NULL : h;
}
static bool disk_read(void *h, uint64_t off, void *buf, uint64_t n) {
    for (uint8_t *p = buf; n;) {
        DWORD want = n > 1u << 30 ? 1u << 30 : (DWORD)n, got = 0;
        OVERLAPPED o = {.Offset = (DWORD)off, .OffsetHigh = (DWORD)(off >> 32)};
        if (!ReadFile(h, p, want, &got, &o) || !got) return false;
        p += got, off += got, n -= got;
    }
    return true;
}
static void disk_close(void *h) { if (h) CloseHandle(h); }
#else
static void *disk_open(const char *path) { int fd = open(path, O_RDONLY | O_CLOEXEC); return fd < 0 ? NULL : (void *)(intptr_t)(fd + 1); }
static bool disk_read(void *h, uint64_t off, void *buf, uint64_t n) {
    for (uint8_t *p = buf; n;) {
        ssize_t got = pread((int)(intptr_t)h - 1, p, n, (off_t)off);
        if (got <= 0) return false;
        p += got, off += (uint64_t)got, n -= (uint64_t)got;
    }
    return true;
}
static void disk_close(void *h) { if (h) close((int)(intptr_t)h - 1); }
#endif

// ------------------------------------------------------------------ the game's own files
static int path_cmp(const char *a, const char *b) {  // (ASCII; mods made on Windows get the case wrong)
    for (;; a++, b++) {
        int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
        if (x != y || !x) return x - y;
    }
}
static int by_path_cmp(const void *a, const void *b) {
    return path_cmp(H->file_path(U, *(const int *)a), H->file_path(U, *(const int *)b));
}
static void game_index(void) {
    free(g_by_path);
    g_ngame = H->file_count(U);
    g_by_path = mt_alloc(sizeof *g_by_path * (size_t)(g_ngame + 1));
    for (int i = 0; i < g_ngame; i++) g_by_path[i] = i;
    qsort(g_by_path, (size_t)g_ngame, sizeof *g_by_path, by_path_cmp);
}
static int game_find(const char *path) {
    if (!g_by_path) game_index();
    int lo = 0, hi = g_ngame - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = path_cmp(path, H->file_path(U, g_by_path[mid]));
        if (!c) return g_by_path[mid];
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return -1;
}

static bool is_pack(const char *path) { return mt_ends_with(path, ".gfpak"); }
static int where_cmp(const void *a, const void *b) {
    const Where *x = a, *y = b;
    return x->hash != y->hash ? (x->hash < y->hash ? -1 : 1) : x->pack - y->pack;
}
static void where_add(uint64_t hash, int pack, int *cap) {
    if (g_nwhere == *cap) g_where = mt_grow(g_where, sizeof *g_where * (size_t)(*cap = *cap ? *cap * 2 : 1 << 17));
    g_where[g_nwhere++] = (Where){hash, pack};
}
static bool game_read(void *user, int source, uint64_t off, void *buf, uint64_t n) {  // (CmReadFn; user: the file's number)
    (void)source;
    return H->file_read(U, (int)(intptr_t)user, off, buf, n);
}
// a FlatBuffer reference at d + at: the place it points to, 0: outside the file
static uint32_t fb_ref(const uint8_t *d, uint32_t n, uint32_t at) {
    uint32_t v;
    if (!at || at > n - 4) return 0;
    memcpy(&v, d + at, 4);
    return v > n - 4 - at ? 0 : at + v;
}
static uint32_t fb_field(const uint8_t *d, uint32_t n, uint32_t table, int f) {
    int32_t back;
    uint16_t vsize, off;
    if (!table) return 0;
    memcpy(&back, d + table, 4);
    int64_t vt = (int64_t)table - back;
    if (vt < 0 || vt > (int64_t)n - 4) return 0;
    memcpy(&vsize, d + vt, 2);
    if (4 + 2 * f + 2 > vsize || vt + vsize > n) return 0;
    memcpy(&off, d + vt + 4 + 2 * f, 2);
    return off && table + off <= n - 8 ? table + off : 0;
}
// The game's own index: a list of packs {hash of the pack's path, [hash of each file's path]}
static bool where_from_index(int *cap) {
    int f = game_find(PACK_INDEX);
    uint64_t size = f < 0 ? 0 : H->file_size(U, f);
    if (size < 64 || size > 64u << 20) return false;
    uint32_t n = (uint32_t)size, count = 0;
    uint8_t *d = malloc(n);
    bool ok = d && H->file_read(U, f, 0, d, n);
    typedef struct { uint64_t hash; int file; } Pack;
    Pack *packs = mt_alloc(sizeof *packs * (size_t)(g_ngame + 1));
    int npacks = 0;
    for (int i = 0; ok && i < g_ngame; i++)
        if (is_pack(H->file_path(U, i))) packs[npacks++] = (Pack){cm_path_hash(H->file_path(U, i)), i};
    uint32_t root, list = 0;
    if (ok) {
        memcpy(&root, d, 4);
        list = root <= n - 4 ? fb_ref(d, n, fb_field(d, n, root, 0)) : 0;
        if (list) memcpy(&count, d + list, 4);
        ok = list && count <= (n - 4 - list) / 4;
    }
    for (uint32_t i = 0; ok && i < count; i++) {
        uint32_t t = fb_ref(d, n, list + 4 + 4 * i), h = fb_field(d, n, t, 0), v = fb_ref(d, n, fb_field(d, n, t, 1)), k = 0;
        uint64_t hash;
        if (!h || !v) continue;
        memcpy(&hash, d + h, 8), memcpy(&k, d + v, 4);
        if (k > (n - 4 - v) / 8) continue;
        for (int p = 0; p < npacks; p++) {
            if (packs[p].hash != hash) continue;
            for (uint32_t j = 0; j < k; j++) memcpy(&hash, d + v + 4 + 8 * j, 8), where_add(hash, packs[p].file, cap);
            break;
        }
    }
    free(packs), free(d);
    return ok && g_nwhere;
}
static void where_index(void) {
    if (g_where_done) return;
    g_where_done = true;
    int cap = 0;
    game_find("");  // (g_ngame)
    if (!where_from_index(&cap))
        for (int i = 0; i < g_ngame; i++) {
            CmPackEntry *e = NULL;
            if (!is_pack(H->file_path(U, i))) continue;
            int n = cm_pack_list(H->file_size(U, i), game_read, (void *)(intptr_t)i, 0, &e);
            for (int k = 0; k < n; k++) where_add(e[k].hash, i, &cap);
            free(e);
        }
    if (g_nwhere) qsort(g_where, (size_t)g_nwhere, sizeof *g_where, where_cmp);
}
// the packs that have the path: how many, *first in g_where
static int packs_of(const char *path, int *first) {
    where_index();
    uint64_t hash = cm_path_hash(path);
    int lo = 0, hi = g_nwhere;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (g_where[mid].hash < hash) lo = mid + 1; else hi = mid;
    }
    int n = 0;
    while (lo + n < g_nwhere && g_where[lo + n].hash == hash) n++;
    *first = lo;
    return n;
}

// The game's own version of a file, whole (malloc'd): loose, or unpacked from the first pack that has it
static uint8_t *original(int game, int pack0, int npacks, const char *path, uint64_t *size) {
    if (game >= 0) {
        uint64_t n = H->file_size(U, game);
        uint8_t *d = n < SIZE_MAX ? malloc((size_t)n + 1) : NULL;
        if (d && !H->file_read(U, game, 0, d, n)) free(d), d = NULL;
        *size = n;
        return d;
    }
    if (!npacks) return NULL;
    int pack = g_where[pack0].pack;
    uint64_t hash = cm_path_hash(path);
    CmPackEntry *e = NULL;
    uint8_t *out = NULL, *in = NULL;
    int n = cm_pack_list(H->file_size(U, pack), game_read, (void *)(intptr_t)pack, 0, &e);
    for (int i = 0; i < n; i++) {
        if (e[i].hash != hash) continue;
        out = malloc((size_t)e[i].size + 1), in = malloc((size_t)e[i].packed + 1);
        *size = e[i].size;
        bool ok = out && in && H->file_read(U, pack, e[i].offset, in, e[i].packed);
        if (ok && !e[i].level) ok = e[i].packed == e[i].size, memcpy(out, in, ok ? e[i].size : 0);
        else if (ok) ok = H->unpack && H->unpack(U, e[i].type, in, e[i].packed, out, e[i].size);
        if (!ok) free(out), out = NULL;
        break;
    }
    if (!out) mt_log(L, MT_LOG_WARN, "can't unpack the game's own %s from %s", path, H->file_path(U, pack));
    free(in), free(e);
    return out;
}

static bool orig_load(const char *path) {
    if (g_orig_path && !strcmp(g_orig_path, path)) return g_orig != NULL;
    free(g_orig_path), free(g_orig);
    int first = 0, n = packs_of(path, &first);
    g_orig_path = mt_strdup(path), g_orig_size = 0;
    g_orig = original(-1, first, n, path, &g_orig_size);
    return g_orig != NULL;
}
int64_t cm_original_size(void *user, const char *path) {
    (void)user;
    int f = game_find(path);
    return f >= 0 ? (int64_t)H->file_size(U, f) : orig_load(path) ? (int64_t)g_orig_size : -1;
}
int64_t cm_original_read(void *user, const char *path, uint64_t off, void *buf, uint64_t n) {
    int64_t size = cm_original_size(user, path);
    int f = game_find(path);
    if (size < 0) return -1;
    if (off >= (uint64_t)size) return 0;
    if (n > (uint64_t)size - off) n = (uint64_t)size - off;
    if (f >= 0) return H->file_read(U, f, off, buf, n) ? (int64_t)n : -1;
    memcpy(buf, g_orig + off, (size_t)n);
    return (int64_t)n;
}
int cm_original_has(void *user, const char *path) {
    int first;
    (void)user;
    return game_find(path) >= 0 || packs_of(path, &first) > 0;
}

// ------------------------------------------------------------------ what the player is told
static void on_conflict(void *user, const CmConflict *c) {
    (void)user;
    g_clashes = mt_grow(g_clashes, sizeof *g_clashes * (size_t)(g_nclash + 1));
    g_clashes[g_nclash++] = (CmClash){mt_strdup(c->path), mt_strdup(c->what), mt_strdup(c->winner), mt_strdup(c->loser)};
    if (g_nclash <= 100) mt_log(L, MT_LOG_INFO, "conflict in %s, %s: %s wins over %s", c->path, c->what, c->winner, c->loser);
}
static void on_note(void *user, const char *mod, const char *text) {
    const Entry *e = user;
    mt_log(L, MT_LOG_WARN, "%s: %s: %s", mod ? mod : "?", e->path, text);
    for (int i = 0; mod && i < e->n; i++) {
        if (!e->src[i].id || strcmp(e->src[i].name, mod)) continue;
        char *s = mt_fmt("%s: %s", e->path, text);
        mt_loader_note(L, e->src[i].id, s);
        free(s);
        break;
    }
}
int cm_clash_count(void) { return g_nclash; }
const CmClash *cm_clash_at(int i) { return i >= 0 && i < g_nclash ? &g_clashes[i] : NULL; }

// ------------------------------------------------------------------ gathering
typedef struct { char *path; Source s; int seq; } Found;
typedef struct { Found *v; int n, cap; const char *root; Source s; } Gather;

static void found_add(Gather *g, const char *path, size_t len, char *host, uint64_t size) {
    if (g->n == g->cap) g->v = mt_grow(g->v, sizeof *g->v * (size_t)(g->cap = g->cap ? g->cap * 2 : 256));
    Found *f = &g->v[g->n];
    *f = (Found){mt_strndup(path, len), g->s, g->n};
    f->s.host = host, f->s.size = size;
    g->n++;
}
static void gather_file(void *user, const char *rel) {
    Gather *g = user;
    const char *base = strrchr(rel, '/');
    size_t len = strlen(rel);
    base = base ? base + 1 : rel;
    if (rel[0] == '.' || strstr(rel, "/.") || !strcmp(base, "Thumbs.db") || !strcmp(base, "desktop.ini")) return;
    char *host = mt_path_join(g->root, rel);
    uint64_t size = 0;
    int64_t time;
    if (mt_file_info(host, &size, &time)) { free(host); return; }
    if (g->s.kind == CM_CHANGES) {
        char also[1024];
        if (!mt_ends_with(rel, ".toml")) { free(host); return; }
        char *path = mt_strndup(rel, len -= 5);
        if (!cm_takes_changes(path)) {
            mt_log(L, MT_LOG_WARN, "%s: changes/%s is left out: this kind of file has no named values", g->s.name, rel);
            mt_loader_note(L, g->s.id, "a changes file for a kind of file that has no named values (see the log)");
            free(host), free(path);
            return;
        }
        if (cm_changes_also(path, also, sizeof also)) found_add(g, also, strlen(also), mt_strdup(host), size);
        free(path);
    }
    found_add(g, rel, len, host, size);
}
static void gather_root(Gather *g, const char *root, int kind) {
    if (!root) return;
    g->root = root, g->s.kind = kind;
    mt_walk_files(root, gather_file, g);
}
static int found_cmp(const void *a, const void *b) {
    const Found *x = a, *y = b;
    int c = path_cmp(x->path, y->path);
    return c ? c : x->s.order != y->s.order ? x->s.order - y->s.order : x->seq - y->seq;
}

static void entries_free(void) {
    for (int i = 0; i < g_n; i++) {
        Entry *e = &g_entries[i];
        for (int k = 0; e->open && k <= e->n; k++) disk_close(e->open[k]);
        for (int k = 0; k < e->n; k++) free(e->src[k].host);
        free(e->path), free(e->src), free(e->alive), free(e->broken), free(e->owner_name_copy), free(e->mem), free(e->open);
        cm_pack_free(e->pack);
    }
    for (int i = 0; i < g_nclash; i++) free((char *)g_clashes[i].path), free((char *)g_clashes[i].what), free((char *)g_clashes[i].winner), free((char *)g_clashes[i].loser);
    free(g_entries), free(g_list), free(g_owners), free(g_list_entry), free(g_mod_stats), free(g_clashes);
    g_entries = NULL, g_list = NULL, g_owners = NULL, g_list_entry = NULL, g_mod_stats = NULL, g_clashes = NULL;
    g_n = g_nlist = g_nmod_stats = g_nclash = 0;
}

static void gather(const CmLayer *layers, int nlayers) {
    Gather g = {0};
    for (int i = 0; i < L->norder; i++) {
        Mod *m = L->order[i];
        if (m->info.state != MT_STATE_OK) continue;
        g.s = (Source){.id = m->info.id, .name = m->info.name, .order = i};
        gather_root(&g, m->patched_root, CM_FILE);  // (a mod's own whole file wins over its patch: the later one, below)
        gather_root(&g, m->data_root, CM_FILE);
        gather_root(&g, m->romfs_root, CM_FILE);
        gather_root(&g, m->changes_root, CM_CHANGES);
    }
    for (int i = nlayers - 1; i >= 0; i--) {
        g.s = (Source){.name = layers[i].name, .order = L->norder + nlayers - i};
        gather_root(&g, layers[i].root, CM_FILE);
    }
    if (!g.n) return;
    qsort(g.v, (size_t)g.n, sizeof *g.v, found_cmp);
    g_entries = mt_alloc(sizeof *g_entries * (size_t)g.n);
    for (int i = 0; i < g.n;) {
        int k = i;
        while (k < g.n && !path_cmp(g.v[i].path, g.v[k].path)) k++;
        Entry *e = &g_entries[g_n++];
        e->src = mt_alloc(sizeof *e->src * (size_t)(k - i));
        for (int j = i; j < k; j++) {
            Source *last = e->n ? &e->src[e->n - 1] : NULL;
            if (last && last->order == g.v[j].s.order && last->kind == CM_FILE && g.v[j].s.kind == CM_FILE) {
                free(last->host);
                *last = g.v[j].s;
            } else e->src[e->n++] = g.v[j].s;
        }
        e->game = game_find(g.v[i].path);
        e->path = mt_strdup(e->game >= 0 ? H->file_path(U, e->game) : g.v[i].path);
        if (e->game < 0) {
            e->npacks = packs_of(e->path, &e->pack0);
            if (!e->npacks) {  // (or with the wrong case: the names in packs are in small letters)
                char *low = mt_strdup(e->path);
                mt_lower(low);
                e->npacks = packs_of(low, &e->pack0);
                if (e->npacks) free(e->path), e->path = low; else free(low);
            }
        }
        for (; i < k; i++) free(g.v[i].path);
    }
    free(g.v);
}

// ------------------------------------------------------------------ one path
typedef struct { Entry *e; const CmInput *in; const int *src; void *tmp[64]; int ntmp; } Merging;

static Entry *entry_find(const char *path) {
    int lo = 0, hi = g_n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = path_cmp(path, g_entries[mid].path);
        if (!c) return &g_entries[mid];
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return NULL;
}
static void entry_finish(Entry *e);

// the second file a merge asks for (cm_merge.h)
static bool merge_other(void *user, int who, const char *path, CmBlob *out) {
    Merging *m = user;
    Entry *o = entry_find(path);
    uint8_t *d = NULL;
    size_t n = 0;
    if (m->ntmp == (int)(sizeof m->tmp / sizeof *m->tmp)) return false;
    if (who >= 0) {
        const Source *s = &m->e->src[m->src[who]];
        for (int i = 0; o && i < o->n; i++)
            if (o->src[i].order == s->order && o->src[i].kind == CM_FILE) { d = (uint8_t *)mt_read_file(o->src[i].host, &n); break; }
    } else {
        if (who == CM_FINAL && o) entry_finish(o);
        if (who == CM_FINAL && o && o->state == DONE && !o->dropped) {
            if (o->mem) { *out = (CmBlob){o->mem, o->size}; return true; }
            if (o->host) d = (uint8_t *)mt_read_file(o->host, &n);
        } else {
            uint64_t size = 0;
            int first = 0, game = game_find(path), k = game < 0 ? packs_of(path, &first) : 0;
            d = original(game, first, k, path, &size);
            n = (size_t)size;
        }
    }
    if (!d) return false;
    m->tmp[m->ntmp++] = d;
    *out = (CmBlob){d, n};
    return true;
}
static void merge_conflict(void *user, const CmConflict *c) {
    Merging *m = user;
    on_conflict(NULL, c);
    if (!m || !m->e || !m->e->alive || !c || !c->what || strcmp(c->what, "the whole file") || !c->winner || !c->loser) return;
    Entry *e = m->e;
    int win = -1;
    for (int i = e->n - 1; i >= 0; i--) {
        if (e->src[i].name && !strcmp(e->src[i].name, c->winner)) { win = i; break; }
    }
    if (win < 0) return;
    for (int i = 0; i < win; i++) {
        if (e->src[i].order < e->src[win].order && e->src[i].name && !strcmp(e->src[i].name, c->loser)) e->alive[i] = false;
    }
}
static void merge_note(void *user, const char *mod, const char *text) {
    Merging *m = user;
    Entry *e = m->e;
    on_note(e, mod, text);
    if (!e || !e->alive || !e->broken || !mod || !text) return;
    bool rejected_changes = !strncmp(text, "the changes file can't be read:", 31) ||
        !strcmp(text, "the game has no such file, so the changes file is left out.") ||
        !strncmp(text, "changes files don't work here:", 30) ||
        !strcmp(text, "the labels (.tbl) are missing, so a changes file can't be used.");
    bool rejected_file = !strncmp(text, "the file is damaged or not of the kind", 38) ||
        !strncmp(text, "the pack is damaged or can't be read", 36) ||
        !strcmp(text, "the pack can't be read.");
    if (!rejected_changes && !rejected_file) return;
    for (int i = 0; i < e->n; i++) {
        if (!e->src[i].name || strcmp(e->src[i].name, mod)) continue;
        if (rejected_changes && e->src[i].kind != CM_CHANGES) continue;
        if (rejected_file && e->src[i].kind != CM_FILE) continue;
        e->alive[i] = false;
        e->broken[i] = true;
    }
}

static bool unpack(void *user, int type, const void *packed, size_t n, void *out, size_t size) {
    (void)user;
    return H->unpack && H->unpack(U, type, packed, n, out, size);
}

static bool show(const char *path, const char *out_dir) {
    uint64_t size = 0, n = 0;
    int first = 0, game = game_find(path), npacks = game < 0 ? packs_of(path, &first) : 0;
    uint8_t *d = cm_takes_changes(path) ? original(game, first, npacks, path, &size) : NULL, *text = NULL;
    Merging m = {0};
    CmHost host = {.user = &m, .other = merge_other};
    char *to = mt_fmt("%s/%s.toml", out_dir, path), *dir = mt_strdup(to);
    *strrchr(dir, '/') = 0;
    bool ok = d && cm_show(path, (CmBlob){d, size}, &host, &text, &n) == CM_OK && !mt_mkdirs(dir) && !mt_write_file(to, (const char *)text, (size_t)n);
    for (int i = 0; i < m.ntmp; i++) free(m.tmp[i]);
    free(d), free(text), free(to), free(dir);
    return ok;
}
void cm_files_show(const char *what, const char *out_dir) {
    MtStrs paths = {0};
    int written = 0;
    game_find("");  // (g_ngame)
    for (const char *p = what; *p;) {
        size_t n = strcspn(p, "|");
        char *one = mt_strndup(p, n);
        if (n && one[n - 1] != '/') mt_strs_add(&paths, one);
        else if (n) {
            for (int i = 0; i < g_ngame; i++) {
                const char *path = H->file_path(U, i);
                if (!strncmp(path, one, n) && cm_takes_changes(path)) mt_strs_add(&paths, path);
            }
        }
        free(one);
        p += n + (p[n] == '|');
    }
    for (int i = 0; i < paths.n; i++) {
        bool ok = show(paths.v[i], out_dir);
        written += ok;
        if (!ok) mt_log(L, MT_LOG_WARN, "%s: no names to show (is the path right, and is it a file that takes changes files?)", paths.v[i]);
    }
    mt_log(L, MT_LOG_INFO, "the names of %d files are in the mods folder, in .loader/names", written);
    mt_strs_free(&paths);
}

static void entry_file(Entry *e, const Source *s) { e->host = s->host, e->size = s->size; }

static void entry_finish(Entry *e) {
    if (e->state != TO_DO || is_pack(e->path)) return;
    e->state = BUSY;
    e->alive = mt_alloc((size_t)(e->n ? e->n : 1));
    e->broken = mt_alloc((size_t)(e->n ? e->n : 1));
    int last = -1, nfiles = 0, changes = 0;
    uint64_t largest = 0;
    for (int i = 0; i < e->n; i++) {
        if (e->src[i].kind == CM_FILE) last = i, nfiles++; else changes++;
        if (e->src[i].size > largest) largest = e->src[i].size;
    }
    if (nfiles == 1 && !changes) {
        entry_file(e, &e->src[last]);
        e->alive[last] = true;
    } else if (largest > MAX_MERGE) {
        for (int i = 0; i < last; i++) on_conflict(NULL, &(CmConflict){e->path, "the whole file", e->src[last].name, e->src[i].name});
        entry_file(e, &e->src[last]);
        e->alive[last] = true;
    } else {
        CmInput *in = mt_alloc(sizeof *in * (size_t)e->n);
        int *src = mt_alloc(sizeof *src * (size_t)e->n), n = 0;
        bool *unchanged = mt_alloc((size_t)(e->n + 1));
        Merging m = {.e = e, .in = in, .src = src};
        for (int i = 0; i < e->n; i++) {
            size_t size;
            uint8_t *d = (uint8_t *)mt_read_file(e->src[i].host, &size);
            if (!d) {
                e->broken[i] = true;
                on_note(e, e->src[i].name, "can't be read");
                continue;
            }
            in[n] = (CmInput){e->src[i].name, e->src[i].kind, {d, size}};
            e->alive[i] = true;
            src[n++] = i;
        }
        CmBlob orig = {0};
        orig.data = original(e->game, e->pack0, e->npacks, e->path, &orig.size);
        for (int k = 0; k < n; k++) {
            if (in[k].kind == CM_FILE && orig.data && in[k].data.size == orig.size &&
                (!orig.size || !memcmp(in[k].data.data, orig.data, (size_t)orig.size)))
                unchanged[src[k]] = true;
        }
        bool all_same_file = (n > 1 && changes == 0);
        for (int k = 1; k < n && all_same_file; k++) {
            all_same_file = in[k].data.size == in[0].data.size &&
                (!in[0].data.size || !memcmp(in[k].data.data, in[0].data.data, (size_t)in[0].data.size));
        }
        CmHost host = {.user = &m, .conflict = merge_conflict, .note = merge_note, .other = merge_other};
        int rc = n ? cm_merge(e->path, orig, in, n, &host, &e->mem, &e->size) : CM_NOTHING;
        if (rc != CM_OK && last >= 0) {
            memset(e->alive, 0, (size_t)e->n);
            entry_file(e, &e->src[last]);
            e->alive[last] = true;
            e->broken[last] = false;
        } else if (rc != CM_OK) {
            memset(e->alive, 0, (size_t)e->n);
            e->dropped = true;
        } else if (all_same_file) {
            memset(e->alive, 0, (size_t)e->n);
            e->alive[src[n - 1]] = true;
        } else {
            bool any_changed = false;
            int last_alive = -1;
            for (int i = 0; i < e->n; i++) {
                if (!e->alive[i]) continue;
                last_alive = i;
                if (!unchanged[i]) any_changed = true;
            }
            if (any_changed) {
                for (int i = 0; i < e->n; i++) if (e->alive[i] && unchanged[i]) e->alive[i] = false;
            } else if (last_alive >= 0) {
                memset(e->alive, 0, (size_t)e->n);
                e->alive[last_alive] = true;
            }
        }
        if (rc == CM_OK) {
            MtBuf who = {0};
            for (int i = 0; i < n; i++) mt_buf_fmt(&who, "%s%s", i ? ", " : "", in[i].mod);
            mt_log(L, MT_LOG_INFO, "%s: merged from %s", e->path, who.p);
            free(who.p);
        } else {
            const char *why = e->dropped ? "left as the game has it"
                : rc == CM_NO_MEMORY ? "not enough memory to merge it: the last mod's file is used"
                : "could not be merged: the last mod's file is used";
            mt_log(L, MT_LOG_WARN, "%s: %s", e->path, why);
        }
        for (int i = 0; i < n; i++) free((void *)in[i].data.data);
        for (int i = 0; i < m.ntmp; i++) free(m.tmp[i]);
        free((void *)orig.data), free(unchanged), free(in), free(src);
    }
    e->state = DONE;
}

// ------------------------------------------------------------------ packs
static bool pack_source(void *user, int source, uint64_t off, void *buf, uint64_t n) {
    Entry *e = user;
    if (!source) return e->game >= 0 && H->file_read(U, e->game, off, buf, n);
    return source <= e->n && e->open[source] && disk_read(e->open[source], off, buf, n);
}
typedef struct { int pack; const Entry *e; } Hidden;  // a loose file and a pack that has it
static int hidden_cmp(const void *a, const void *b) {
    const Hidden *x = a, *y = b;
    return x->pack != y->pack ? x->pack - y->pack : x->e < y->e ? -1 : x->e > y->e;
}
static void pack_finish(Entry *e, const Hidden *h, int nh) {
    e->state = DONE;
    if (e->n > 0) {
        e->alive = mt_alloc((size_t)e->n);
        e->broken = mt_alloc((size_t)e->n);
    }
    if (e->n == 1 && !nh) {
        entry_file(e, &e->src[0]);
        e->alive[0] = true;
        return;
    }
    CmPackInput *in = mt_alloc(sizeof *in * (size_t)(e->n + 1));
    CmLoose *loose = mt_alloc(sizeof *loose * (size_t)(nh + 1));
    e->open = mt_alloc(sizeof *e->open * (size_t)(e->n + 1));
    for (int i = 0; i < e->n; i++) {
        in[i] = (CmPackInput){e->src[i].name, e->src[i].size};
        if (!(e->open[i + 1] = disk_open(e->src[i].host))) {
            on_note(e, e->src[i].name, "can't be read");
            in[i].size = 0;
            e->broken[i] = true;
        } else {
            e->alive[i] = true;
        }
    }
    for (int i = 0; i < nh; i++) {
        const Entry *he = h[i].e;
        const Source *s = &he->src[he->n - 1];
        if (he->alive) {
            for (int k = he->n - 1; k >= 0; k--) {
                if (he->alive[k]) { s = &he->src[k]; break; }
            }
        }
        loose[i] = (CmLoose){.hash = cm_path_hash(he->path), .mod = s->name};
        for (int k = 0; k < e->n; k++) loose[i].before += e->src[k].order <= s->order;
    }
    Merging m = {.e = e};
    CmHost host = {.user = &m, .conflict = merge_conflict, .note = merge_note, .unpack = unpack};
    int rc = cm_merge_pack(e->path, e->game >= 0 ? H->file_size(U, e->game) : 0, in, e->n, loose, nh, pack_source, e, &host, &e->pack);
    if (rc == CM_OK) {
        e->size = e->pack->size;
        mt_log(L, MT_LOG_INFO, "%s: %d entries from mods, %d new, %d served as loose files", e->path, e->pack->replaced, e->pack->added, e->pack->hidden);
        if (e->n == 0 && nh > 0) {
            const Source *best = NULL;
            int distinct = 0;
            int *seen_orders = NULL;
            int cap_orders = 0;
            for (int i = 0; i < nh; i++) {
                const Entry *he = h[i].e;
                for (int k = 0; k < he->n; k++) {
                    if (he->alive ? !he->alive[k] : k != he->n - 1) continue;
                    const Source *s = &he->src[k];
                    if (!best || s->order > best->order) best = s;
                    bool seen = false;
                    for (int j = 0; j < distinct && !seen; j++) seen = seen_orders[j] == s->order;
                    if (!seen) {
                        if (distinct == cap_orders)
                            seen_orders = mt_grow(seen_orders, sizeof *seen_orders * (size_t)(cap_orders = cap_orders ? cap_orders * 2 : 16));
                        seen_orders[distinct++] = s->order;
                    }
                }
            }
            free(seen_orders);
            bool from_layer = !best || best->id == NULL;
            if (from_layer) {
                free(e->owner_name_copy);
                e->owner_name_copy = mt_strdup(best && best->name ? best->name : "");
            }
            e->owner = (CmFileOwner){
                .path = e->path,
                .owner_id = best ? best->id : NULL,
                .owner_name = from_layer ? e->owner_name_copy : best->name,
                .contributors = distinct,
                .merged = distinct >= 2,
                .from_layer = from_layer,
            };
        }
    } else if (e->n) {
        memset(e->alive, 0, (size_t)e->n);
        entry_file(e, &e->src[e->n - 1]);
        e->alive[e->n - 1] = true;
        e->broken[e->n - 1] = false;
    } else {
        e->dropped = true;
        mt_log(L, MT_LOG_WARN, "%s: can't be read, so the mods' files in it have no effect", e->path);
    }
    free(in), free(loose);
}
static void packs_finish(void) {
    Hidden *h = NULL;
    int n = 0, cap = 0, missing = 0;
    for (int i = 0; i < g_n; i++) {
        const Entry *e = &g_entries[i];
        if (e->dropped || e->game >= 0) continue;
        for (int k = 0; k < e->npacks; k++) {
            if (n == cap) h = mt_grow(h, sizeof *h * (size_t)(cap = cap ? cap * 2 : 64));
            h[n++] = (Hidden){g_where[e->pack0 + k].pack, e};
        }
    }
    if (n) qsort(h, (size_t)n, sizeof *h, hidden_cmp);
    // packs no mod brings whole get an entry of their own: `h` points into g_entries, so the new ones go to a list first
    int *extra = mt_alloc(sizeof *extra * (size_t)(n + 1));
    for (int i = 0; i < n; i++)
        if ((!i || h[i].pack != h[i - 1].pack) && !entry_find(H->file_path(U, h[i].pack))) extra[missing++] = i;
    for (int i = 0; i < g_n; i++) {
        Entry *e = &g_entries[i];
        if (!is_pack(e->path)) continue;
        int a = 0, b;
        while (a < n && h[a].pack != e->game) a++;
        for (b = a; b < n && h[b].pack == e->game; b++) {}
        pack_finish(e, b > a ? h + a : NULL, b - a);
    }
    Entry *add = mt_alloc(sizeof *add * (size_t)(missing + 1));
    for (int k = 0; k < missing; k++) {
        int a = extra[k], b = a;
        while (b < n && h[b].pack == h[a].pack) b++;
        add[k] = (Entry){.path = mt_strdup(H->file_path(U, h[a].pack)), .game = h[a].pack};
        pack_finish(&add[k], h + a, b - a);
    }
    if (missing) {
        for (int k = 0; k < missing; k++) if (add[k].open) free(add[k].open), add[k].open = NULL;  // (only the game's own pack)
        g_entries = mt_grow(g_entries, sizeof *g_entries * (size_t)(g_n + missing));
        memcpy(g_entries + g_n, add, sizeof *add * (size_t)missing);
        g_n += missing;
    }
    free(add), free(extra), free(h);
}

// ------------------------------------------------------------------ the list
static int entry_cmp(const void *a, const void *b) { return strcmp((*(Entry *const *)a)->path, (*(Entry *const *)b)->path); }

static void summary(void) {
    for (int i = 0; i < L->norder; i++) {  // each mod's part, and a hint when nothing of it fits
        Mod *m = L->order[i];
        int own = 0, packed = 0, fresh = 0;
        if (m->info.state != MT_STATE_OK) continue;
        for (int k = 0; k < g_n; k++)
            for (int j = 0; j < g_entries[k].n; j++) {
                const Entry *e = &g_entries[k];
                if (e->src[j].order != i) continue;
                if (e->game >= 0) own++; else if (e->npacks) packed++; else fresh++;
            }
        if (own + packed + fresh) mt_log(L, MT_LOG_INFO, "%s: %d of the game's files, %d inside packs, %d new", m->info.name, own, packed, fresh);
        if (fresh && !own && !packed) mt_loader_note(L, m->info.id, "none of its files is one of the game's: the folder level may be wrong");
    }
}

static void entry_finalize_owner(Entry *e) {
    int distinct = 0, alive_distinct = 0;
    const Source *winner = NULL;
    for (int i = 0; i < e->n;) {
        int j = i;
        bool any_alive = false;
        while (j < e->n && e->src[j].order == e->src[i].order) {
            if (e->alive && e->alive[j]) any_alive = true;
            j++;
        }
        distinct++;
        if (any_alive) {
            alive_distinct++;
            winner = &e->src[j - 1];
        }
        i = j;
    }
    if (!winner) winner = &e->src[e->n - 1];
    bool is_merged = alive_distinct >= 2;
    bool from_layer = (winner->id == NULL);
    if (from_layer) {
        free(e->owner_name_copy);
        e->owner_name_copy = mt_strdup(winner->name ? winner->name : "");
    }
    e->owner = (CmFileOwner){
        .path = e->path,
        .owner_id = winner->id,
        .owner_name = from_layer ? e->owner_name_copy : winner->name,
        .contributors = distinct,
        .merged = is_merged,
        .from_layer = from_layer,
    };
    bool is_new = (e->game < 0 && e->npacks == 0);
    for (int i = 0; i < e->n;) {
        int j = i;
        int ord = e->src[i].order;
        bool any_alive = false, all_broken = true;
        while (j < e->n && e->src[j].order == ord) {
            if (e->alive && e->alive[j]) any_alive = true;
            if (!e->broken || !e->broken[j]) all_broken = false;
            j++;
        }
        if (e->src[i].id != NULL && ord >= 0 && ord < g_nmod_stats) {
            if (any_alive) {
                g_mod_stats[ord].active++;
                if (is_merged) g_mod_stats[ord].merged++;
                if (is_new) g_mod_stats[ord].new_files++;
            } else if (!all_broken) {
                g_mod_stats[ord].shadowed++;
            }
        }
        i = j;
    }
}

int cm_files_build(const CmLayer *layers, int nlayers) {
    uint64_t t0 = mt_time_ns();
    entries_free();
    free(g_by_path), free(g_where);
    g_by_path = NULL, g_where = NULL, g_nwhere = 0, g_where_done = false;
    gather(layers, nlayers);
    for (int i = 0; i < g_n; i++) entry_finish(&g_entries[i]);
    packs_finish();
    summary();
    free(g_orig_path), free(g_orig), free(g_where), free(g_by_path);  // (they are only needed here)
    g_orig_path = NULL, g_orig = NULL, g_where = NULL, g_by_path = NULL, g_nwhere = 0, g_where_done = false;
    g_list = mt_alloc(sizeof *g_list * (size_t)(g_n + 1));
    g_owners = mt_alloc(sizeof *g_owners * (size_t)(g_n + 1));
    g_list_entry = mt_alloc(sizeof *g_list_entry * (size_t)(g_n + 1));
    g_nmod_stats = L ? mt_loader_count(L) : 0;
    g_mod_stats = mt_alloc(sizeof *g_mod_stats * (size_t)(g_nmod_stats + 1));
    for (int i = 0; i < g_n; i++) {
        if (g_entries[i].dropped) continue;
        if (g_entries[i].n > 0) entry_finalize_owner(&g_entries[i]);
        g_list_entry[g_nlist++] = &g_entries[i];
    }
    if (g_nlist) qsort(g_list_entry, (size_t)g_nlist, sizeof *g_list_entry, entry_cmp);
    for (int i = 0; i < g_nlist; i++) {
        g_list[i] = (CmFile){g_list_entry[i]->path, g_list_entry[i]->size, g_list_entry[i]->host};
        g_owners[i] = g_list_entry[i]->owner;
        g_owners[i].path = g_list_entry[i]->path;
    }
    mt_log(L, MT_LOG_INFO, "%d game files from mods, %d conflicts (%.0f ms)", g_nlist, g_nclash, (double)(mt_time_ns() - t0) / 1e6);
    return g_nlist;
}
const CmFile *cm_files_at(int i) { return i >= 0 && i < g_nlist ? &g_list[i] : NULL; }
const CmFileOwner *cm_file_owner_at(int i) { return i >= 0 && i < g_nlist ? &g_owners[i] : NULL; }
bool cm_mod_file_stats(int mod, CmModFileStats *out) {
    if (!L || !out || mod < 0 || mod >= mt_loader_count(L)) return false;
    if (mod < g_nmod_stats && g_mod_stats) *out = g_mod_stats[mod];
    else memset(out, 0, sizeof *out);
    return true;
}

int64_t cm_files_read(int i, uint64_t off, void *buf, uint64_t n) {
    if (i < 0 || i >= g_nlist) return -1;
    Entry *e = g_list_entry[i];
    if (off >= e->size) return 0;
    if (n > e->size - off) n = e->size - off;
    if (e->mem) { memcpy(buf, e->mem + off, (size_t)n); return (int64_t)n; }
    if (e->pack) return cm_pack_read(e->pack, pack_source, e, off, buf, n) ? (int64_t)n : -1;
    void *h = disk_open(e->host);
    bool ok = h && disk_read(h, off, buf, n);
    disk_close(h);
    return ok ? (int64_t)n : -1;
}
