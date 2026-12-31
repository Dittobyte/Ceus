// Packs (.gfpak): merged entry by entry, compared as they are packed, without loading them. The result is a list of ranges: the
// original with a new head, other mods' entries in the place of its own where they fit, the rest behind its end.
// The head: "GFLXPACK", version, 0, u32 files, u32 folders, u64 entry table, u64 hash list, u64 folders[]. An entry: u16 level, u16 type,
// u32 size, u32 packed size, u32 0xCC, u64 offset. A folder: u64 hash, u32 files, u32 0xCC, then {u64 name hash, u32 number, u32 0xCC}.
#include "cm_merge_int.h"

#include "mt_internal.h"

enum { HEAD = 40, ENTRY = 24, MAX_FILES = 1 << 20, CHUNK = 1 << 18, FEW = 16 };

typedef struct { CmReadFn read; void *user; int source; uint64_t size; } Source;
typedef struct { uint8_t *head; uint64_t head_size; uint64_t entries, hashes; int n, folders; } Tables;   // the file up to its first data

static bool src_read(const Source *s, uint64_t at, void *buf, uint64_t n) {
    return at <= s->size && n <= s->size - at && (!n || s->read(s->user, s->source, at, buf, n));
}
static const uint8_t *entry_of(const Tables *t, int i) { return t->head + t->entries + (uint64_t)i * ENTRY; }
static uint64_t hash_of(const Tables *t, int i) { return cm_r64(t->head + t->hashes + 8ull * (uint64_t)i); }

// The tables, all offsets checked. They are in front of the data in the game's packs.
static bool tables_read(Cm *c, const Source *s, Tables *t) {
    uint8_t h[HEAD];
    if (!src_read(s, 0, h, HEAD) || memcmp(h, "GFLXPACK", 8)) return false;
    const uint32_t n = cm_r32(h + 16), folders = cm_r32(h + 20);
    *t = (Tables){.entries = cm_r64(h + 24), .hashes = cm_r64(h + 32), .n = (int)n, .folders = (int)folders};
    if (n > MAX_FILES || folders > MAX_FILES || t->entries > s->size || t->hashes > s->size) return false;
    uint64_t end = HEAD + 8ull * folders;
    if (t->entries + ENTRY * (uint64_t)n > end) end = t->entries + ENTRY * (uint64_t)n;
    if (t->hashes + 8ull * n > end) end = t->hashes + 8ull * n;
    if (end > s->size || end > 256u << 20) return false;
    uint8_t *e = cm_alloc(c, ENTRY * (uint64_t)n);
    if (!src_read(s, t->entries, e, ENTRY * (uint64_t)n)) return false;
    uint64_t first = s->size;
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t at = cm_r64(e + ENTRY * (uint64_t)i + 16), size = cm_r32(e + ENTRY * (uint64_t)i + 8);
        if (at > s->size || size > s->size - at) return false;
        if (at < first && size) first = at;
    }
    if (first > end && first - end < 64u << 20) end = first;   // (the folder records may come last)
    t->head = cm_alloc(c, end);
    t->head_size = end;
    return src_read(s, 0, t->head, end);
}

typedef struct { int source, index; const char *by; bool sure, gone; } Pick;   // source 0: the original's
typedef struct { uint64_t hash; Pick now; } File;
typedef struct {
    const char *path;
    uint64_t original_size;
    const CmPackInput *in;
    int n;
    const CmLoose *loose;
    int n_loose;
    CmReadFn read;
    void *user;
    CmPack **out;
    int result;
} Job;

static const uint8_t *map_hash(Cm *c, uint64_t h) {
    uint8_t *p = cm_alloc(c, 8);
    cm_w64(p, h);
    return p;
}

// Are two entries the same, as packed? -1: can't be read
typedef struct { uint8_t *bufs; uint64_t left; } Compare;   // left: a limit (a damaged pack may use the same bytes for every entry)
static int same_entry(Cm *c, const Source *a, const uint8_t *ea, const Source *b, const uint8_t *eb, Compare *cmp) {
    if (memcmp(ea, eb, 12)) return 0;      // level, type, both sizes
    if (!cmp->bufs) cmp->bufs = cm_alloc(c, 2 * CHUNK);
    if (cm_r32(ea + 8) > cmp->left) return -1;
    cmp->left -= cm_r32(ea + 8);
    uint64_t left = cm_r32(ea + 8), x = cm_r64(ea + 16), y = cm_r64(eb + 16);
    for (uint64_t k; left; left -= k, x += k, y += k) {
        k = left < CHUNK ? left : CHUNK;
        if (!src_read(a, x, cmp->bufs, k) || !src_read(b, y, cmp->bufs + CHUNK, k)) return -1;
        if (memcmp(cmp->bufs, cmp->bufs + CHUNK, (size_t)k)) return 0;
    }
    return 1;
}

// One entry unpacked, malloc'd. NULL: can't be.
static uint8_t *unpacked(const CmHost *host, const Source *s, const uint8_t *e) {
    const uint32_t size = cm_r32(e + 4), packed = cm_r32(e + 8);
    if (size > 512u << 20 || (!cm_r16(e) && packed < size)) return NULL;
    uint8_t *in = malloc(packed ? packed : 1), *out = NULL;
    if (in && src_read(s, cm_r64(e + 16), in, packed)) {
        if (!cm_r16(e)) return in;         // stored as it is
        out = malloc(size ? size : 1);
        if (out && !host->unpack(host->user, cm_r16(e + 2), in, packed, out, size)) free(out), out = NULL;
    }
    free(in);
    return out;
}

typedef struct { CmRange *v; int n, cap; } Ranges;
static void range_add(Cm *c, Ranges *r, uint64_t at, uint64_t size, int source, uint64_t offset, const uint8_t *mem) {
    if (!size) return;
    CmRange *last = r->n ? &r->v[r->n - 1] : NULL;
    if (last && last->source == source && source >= 0 && last->offset + last->size == offset) { last->size += size; return; }
    if (r->n == r->cap) {
        CmRange *grown = cm_alloc(c, sizeof *grown * (uint64_t)(r->cap = r->cap * 2 + 32));
        if (r->n) memcpy(grown, r->v, sizeof *grown * (size_t)r->n);
        r->v = grown;
    }
    r->v[r->n++] = (CmRange){at, size, source, offset, mem};
}

typedef struct { uint64_t at, size; int source; uint64_t offset; } Piece;
static int by_at(const void *a, const void *b) {
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

// The folder records, with the new files: a record that grows is written anew behind the tables
typedef struct { uint64_t hash; CmBuf files; int n; int index; } Folder;   // index: in the base; -1 new
static bool folder_at(const Tables *t, int i, uint64_t *hash, const uint8_t **files, uint32_t *n) {
    const uint64_t at = cm_r64(t->head + HEAD + 8ull * (uint64_t)i);
    if (at > t->head_size || t->head_size - at < 16) return false;
    *hash = cm_r64(t->head + at);
    *n = cm_r32(t->head + at + 8);
    *files = t->head + at + 16;
    return *n <= (t->head_size - at - 16) / 16;
}

static void pack_run(Cm *c, void *arg) {
    Job *job = arg;
    const int first = job->original_size ? 0 : 1;           // the pack everything is compared with
    Source *src = cm_alloc(c, sizeof *src * (uint64_t)(job->n + 1));
    Tables *t = cm_alloc(c, sizeof *t * (uint64_t)(job->n + 1));
    bool *ok = cm_alloc(c, (uint64_t)job->n + 1);
    for (int i = 0; i <= job->n; i++) {
        src[i] = (Source){job->read, job->user, i, i ? job->in[i - 1].size : job->original_size};
        ok[i] = (i || job->original_size) && tables_read(c, &src[i], &t[i]);
        if (i && !ok[i]) cm_note(c, job->in[i - 1].mod, "the pack is damaged or can't be read. It is left out.");
    }
    int base = first;
    if (first == 0 && !ok[0]) {                             // (the game's own is not a pack we know)
        job->result = CM_NOTHING;
        return;
    }
    while (base <= job->n && !ok[base]) base++;
    if (base > job->n) { job->result = CM_NOTHING; return; }
    const char *base_by = base ? job->in[base - 1].mod : NULL;

    // every file: which source's entry the game gets
    int n = t[base].n, cap = n;
    File *files = cm_alloc(c, sizeof *files * (uint64_t)n);
    CmMap map;
    cm_map_init(c, &map, (uint32_t)n);
    for (int i = 0; i < n; i++) {
        files[i] = (File){hash_of(&t[base], i), {base, i, base_by, base != 0, false}};
        if (cm_map_get(&map, t[base].head + t[base].hashes + 8ull * (uint64_t)i, 8, 0) < 0)
            cm_map_put(c, &map, t[base].head + t[base].hashes + 8ull * (uint64_t)i, 8, 0, i);
    }
    Compare cmp = {0};
    for (int i = 0; i <= job->n; i++) cmp.left += src[i].size * 8;
    for (int m = base + 1; m <= job->n + 1; m++) {
        // files served loose by mods that load before this pack
        for (int l = 0; l < job->n_loose; l++) {
            const CmLoose *x = &job->loose[l];
            const int before = x->before < base ? base : x->before > job->n ? job->n : x->before;
            if (before != m - 1) continue;
            const int at = cm_map_get(&map, map_hash(c, x->hash), 8, 0);
            if (at < 0) continue;
            Pick *p = &files[at].now;
            const char *mod = x->mod ? x->mod : "?";
            if (p->by && p->sure && strcmp(p->by, mod) && !(p->gone)) cm_conflict(c, cm_fmt(c, "file %016llx", (unsigned long long)x->hash), mod, p->by);
            p->gone = true;
            p->by = mod;
            p->sure = true;
        }
        if (m > job->n || !ok[m]) continue;
        const char *by = job->in[m - 1].mod ? job->in[m - 1].mod : "?";
        // which entries it changed
        const int k = t[m].n;
        int8_t *diff = cm_alloc(c, (uint64_t)k);            // 1: different, 2: perhaps only packed again
        int common = 0, changed = 0, alike = 0;
        for (int i = 0; i < k; i++) {
            const int at = cm_map_get(&map, t[m].head + t[m].hashes + 8ull * (uint64_t)i, 8, 0);
            if (at < 0 || at >= t[base].n) { diff[i] = 1; continue; }
            const uint8_t *a = entry_of(&t[base], at), *b = entry_of(&t[m], i);
            common++;
            const int same = same_entry(c, &src[base], a, &src[m], b, &cmp);
            if (same < 0) { cm_note(c, by, "the pack can't be read."); break; }
            if (same) continue;
            diff[i] = 1;
            changed++;
            if (cm_r32(a + 4) == cm_r32(b + 4)) alike++;
        }
        // A tool that packed everything again: nearly all entries differ, but their sizes don't
        if (common >= FEW && changed * 10 >= common * 8 && alike * 10 >= changed * 8) {
            const CmHost *h = c->host;
            int real = 0, unknown = 0;
            for (int i = 0; i < k; i++) {
                const int at = cm_map_get(&map, t[m].head + t[m].hashes + 8ull * (uint64_t)i, 8, 0);
                if (!diff[i] || at < 0 || at >= t[base].n) continue;
                const uint8_t *a = entry_of(&t[base], at), *b = entry_of(&t[m], i);
                const uint32_t size = cm_r32(a + 4);
                if (size != cm_r32(b + 4)) { real++; continue; }
                uint8_t *x = h && h->unpack ? unpacked(h, &src[base], a) : NULL, *y = x ? unpacked(h, &src[m], b) : NULL;
                if (!x || !y) diff[i] = 2, unknown++;
                else if (!memcmp(x, y, size)) diff[i] = 0;
                else real++;
                free(x), free(y);
            }
            if (unknown)
                cm_note(c, by, "nearly every file in the pack is packed differently from the game's (%d of %d), so what it really changed "
                        "can't be told. Other mods' changes to this pack go first. The mod works better with single files instead of the pack.",
                        changed, common);
            else
                cm_note(c, by, "the pack was packed again as a whole; %d of its %d files are really different. Single files instead of the "
                        "pack would load faster.", real, common);
        }
        for (int i = 0; i < k; i++) {
            if (!diff[i]) continue;
            const uint8_t *key = t[m].head + t[m].hashes + 8ull * (uint64_t)i;
            int at = cm_map_get(&map, key, 8, 0);
            const bool sure = diff[i] == 1;
            if (at < 0) {
                if (n == MAX_FILES) break;
                if (n == cap) {
                    File *grown = cm_alloc(c, sizeof *grown * (uint64_t)(cap = cap * 2 + 16));
                    if (n) memcpy(grown, files, sizeof *grown * (size_t)n);
                    files = grown;
                }
                files[n] = (File){cm_r64(key), {m, i, by, true, false}};
                cm_map_put(c, &map, key, 8, 0, n++);
                continue;
            }
            Pick *p = &files[at].now;
            if (p->by && p->sure && !sure) continue;         // a real change goes before a perhaps
            if (p->by && p->sure && strcmp(p->by, by)) {
                const int same = p->gone ? 0 : same_entry(c, &src[p->source], entry_of(&t[p->source], p->index), &src[m], entry_of(&t[m], i), &cmp);
                if (same == 1) continue;
                cm_conflict(c, cm_fmt(c, "file %016llx", (unsigned long long)files[at].hash), by, p->by);
            }
            *p = (Pick){m, i, by, sure, false};
        }
    }

    // where everything goes
    const Tables *b = &t[base];
    const uint64_t size = src[base].size;
    uint64_t *starts = cm_alloc(c, 8 * ((uint64_t)b->n + 1));
    for (int i = 0; i < b->n; i++) starts[i] = cm_r64(entry_of(b, i) + 16);
    starts[b->n] = size;
    qsort(starts, (size_t)b->n + 1, 8, by_at);
    const int added = n - b->n;
    CmBuf head = {0};
    cm_put(c, &head, b->head, b->head_size);
    uint64_t end = cm_up(size, 16);
    uint8_t *entries = head.p + b->entries;
    CmBuf tail = {0};                                       // with new files: the hash list, the entries and the folders, at the end
    uint64_t tail_at = 0;
    if (added) {
        entries = cm_alloc(c, ENTRY * (uint64_t)n);
        memcpy(entries, b->head + b->entries, ENTRY * (size_t)b->n);
    }
    Piece *pieces = cm_alloc(c, sizeof *pieces * (uint64_t)n);
    uint64_t *taken = cm_alloc(c, 8 * ((uint64_t)n * 2 + 2));   // the places in the original which get something else: start, piece
    int n_in = 0, n_out = 0, replaced = 0, hidden = 0;
    Piece *behind = cm_alloc(c, sizeof *behind * (uint64_t)n);
    for (int i = 0; i < n; i++) {
        const Pick *p = &files[i].now;
        uint8_t *e = entries + (uint64_t)i * ENTRY;
        if (p->source != base) {
            const uint8_t *from = entry_of(&t[p->source], p->index);
            const uint32_t packed = cm_r32(from + 8);
            uint64_t at = 0;
            if (i < b->n) {                                  // its old place, if it fits and nothing else is in it
                const uint64_t was = cm_r64(e + 16);
                int lo = 0, hi = b->n;
                while (lo < hi) { const int mid = (lo + hi) / 2; if (starts[mid] < was) lo = mid + 1; else hi = mid; }
                if (packed <= cm_r32(e + 8) && starts[lo + 1] - was >= packed && starts[lo + 1] != was && was >= b->head_size && was % 16 == 0) at = was;
            }
            memcpy(e, from, 16);
            if (at) pieces[n_in] = (Piece){at, packed, p->source, cm_r64(from + 16)}, taken[2 * n_in] = at, taken[2 * n_in + 1] = (uint64_t)n_in, n_in++;
            else {
                at = end;
                behind[n_out++] = (Piece){at, packed, p->source, cm_r64(from + 16)};
                end = cm_up(end + packed, 16);
            }
            cm_w64(e + 16, at);
            if (i < b->n) replaced++;
        }
        if (p->gone) cm_w32(e + 4, 0), hidden++;
    }
    if (added) {
        tail_at = end;
        const uint64_t hashes = tail.n;
        for (int i = 0; i < n; i++) {
            uint8_t h[8];
            cm_w64(h, files[i].hash);
            cm_put(c, &tail, h, 8);
        }
        cm_align(c, &tail, 16);
        const uint64_t at = tail.n;
        cm_put(c, &tail, entries, ENTRY * (uint64_t)n);
        cm_w64(head.p + 24, tail_at + at);
        cm_w64(head.p + 32, tail_at + hashes);
        cm_w32(head.p + 16, (uint32_t)n);
        // The folder records are not known to be used by the game, but they are kept right: a new file's record comes from its mod's
        // pack. The list of folders grows into the old hash list, which nobody reads any more.
        Folder *folders = cm_alloc(c, sizeof *folders * ((uint64_t)b->folders + (uint64_t)added));
        int n_folders = b->folders;
        CmMap by_hash;
        cm_map_init(c, &by_hash, (uint32_t)b->folders);
        for (int i = 0; i < b->folders; i++) {
            const uint8_t *rec;
            uint32_t cnt;
            uint64_t h;
            folders[i].index = i;
            if (!folder_at(b, i, &h, &rec, &cnt)) continue;
            folders[i].hash = h;
            cm_map_put(c, &by_hash, map_hash(c, h), 8, 0, i);
        }
        CmMap fresh;                                         // (source, its number there) -> our number
        cm_map_init(c, &fresh, (uint32_t)added);
        for (int i = b->n; i < n; i++) {
            uint8_t *key = cm_alloc(c, 8);
            cm_w32(key, (uint32_t)files[i].now.source), cm_w32(key + 4, (uint32_t)files[i].now.index);
            cm_map_put(c, &fresh, key, 8, 0, i);
        }
        for (int m = 1; m <= job->n; m++) {
            uint64_t left = ok[m] ? t[m].head_size / 4 : 0;  // (folders of a damaged pack may all use the same records)
            for (int i = 0; ok[m] && i < t[m].folders; i++) {
                const uint8_t *rec;
                uint32_t cnt;
                uint64_t h;
                if (!folder_at(&t[m], i, &h, &rec, &cnt) || cnt > left) continue;
                left -= cnt;
                for (uint32_t k = 0; k < cnt; k++) {
                    uint8_t key[8], line[16];
                    cm_w32(key, (uint32_t)m), memcpy(key + 4, rec + 16 * k + 8, 4);
                    const int at_new = cm_map_get(&fresh, key, 8, 0);
                    if (at_new < 0) continue;
                    int f = cm_map_get(&by_hash, rec - 16, 8, 0);
                    if (f < 0) {
                        if (n_folders >= b->folders + added || HEAD + 8ull * ((uint64_t)n_folders + 1) > b->hashes + 8ull * (uint64_t)b->n
                            || b->hashes != HEAD + 8ull * (uint64_t)b->folders) continue;
                        f = n_folders++;
                        folders[f] = (Folder){.hash = h, .index = -1};
                        cm_map_put(c, &by_hash, rec - 16, 8, 0, f);
                    }
                    memcpy(line, rec + 16 * k, 16);
                    cm_w32(line + 8, (uint32_t)at_new);
                    cm_put(c, &folders[f].files, line, 16);
                    folders[f].n++;
                }
            }
        }
        for (int f = 0; f < n_folders; f++) {
            if (!folders[f].n) continue;
            const uint8_t *old = NULL;
            uint32_t had = 0;
            uint64_t h = folders[f].hash;
            if (folders[f].index >= 0 && !folder_at(b, f, &h, &old, &had)) continue;
            cm_align(c, &tail, 16);
            cm_w64(head.p + HEAD + 8ull * (uint64_t)f, tail_at + tail.n);
            uint8_t rec[16];
            cm_w64(rec, h), cm_w32(rec + 8, had + (uint32_t)folders[f].n), cm_w32(rec + 12, 0xCC);
            cm_put(c, &tail, rec, 16);
            cm_put(c, &tail, old, 16ull * had);
            cm_put(c, &tail, folders[f].files.p, folders[f].files.n);
        }
        cm_w32(head.p + 20, (uint32_t)n_folders);
        cm_align(c, &tail, 16);
        end = tail_at + tail.n;
    }

    // the ranges
    Ranges r = {0};
    static const uint8_t k_zeros[16] = {0};
    range_add(c, &r, 0, head.n, -1, 0, head.p);
    uint64_t at = head.n;
    qsort(taken, (size_t)n_in, 16, by_at);
    for (int i = 0; i < n_in; i++) {
        const Piece *p = &pieces[taken[2 * i + 1]];
        if (p->at > at) range_add(c, &r, at, p->at - at, base, at, NULL);
        range_add(c, &r, p->at, p->size, p->source, p->offset, NULL);
        at = p->at + p->size;
    }
    if (size > at) range_add(c, &r, at, size - at, base, at, NULL), at = size;
    for (int i = 0; i < n_out; i++) {
        if (behind[i].at > at) range_add(c, &r, at, behind[i].at - at, -1, 0, k_zeros);
        range_add(c, &r, behind[i].at, behind[i].size, behind[i].source, behind[i].offset, NULL);
        at = behind[i].at + behind[i].size;
    }
    if (added) {
        if (tail_at > at) range_add(c, &r, at, tail_at - at, -1, 0, k_zeros);
        range_add(c, &r, tail_at, tail.n, -1, 0, tail.p);
        at = end;
    }

    // one block: the pack, its ranges, their memory
    uint64_t mem = 0;
    for (int i = 0; i < r.n; i++) mem += r.v[i].source < 0 ? r.v[i].size : 0;
    CmPack *pack = malloc((size_t)(sizeof *pack + sizeof(CmRange) * (uint64_t)r.n + mem));
    if (!pack) longjmp(c->oom, 1);
    CmRange *ranges = (CmRange *)(pack + 1);
    uint8_t *to = (uint8_t *)(ranges + r.n);
    for (int i = 0; i < r.n; i++) {
        ranges[i] = r.v[i];
        if (r.v[i].source >= 0) continue;
        memcpy(to, r.v[i].mem, (size_t)r.v[i].size);
        ranges[i].mem = to;
        to += r.v[i].size;
    }
    *pack = (CmPack){at, ranges, r.n, replaced, added, hidden};
    *job->out = pack;
}

int cm_merge_pack(const char *path, uint64_t original_size, const CmPackInput *in, int n, const CmLoose *loose, int n_loose,
                  CmReadFn read, void *read_user, const CmHost *host, CmPack **out) {
    *out = NULL;
    Job job = {path, original_size, in, n < 0 ? 0 : n, loose, n_loose, read, read_user, out, CM_OK};
    return cm_with_arena(path, host, pack_run, &job) ? job.result : CM_NO_MEMORY;
}

bool cm_pack_read(const CmPack *pack, CmReadFn read, void *read_user, uint64_t offset, void *buf, uint64_t size) {
    if (offset > pack->size || size > pack->size - offset) return false;
    int lo = 0, hi = pack->n_ranges;                        // the last range that starts at or before offset
    while (hi - lo > 1) {
        const int mid = (lo + hi) / 2;
        if (pack->ranges[mid].at <= offset) lo = mid;
        else hi = mid;
    }
    for (uint8_t *to = buf; size; lo++) {
        if (lo >= pack->n_ranges) return false;
        const CmRange *r = &pack->ranges[lo];
        const uint64_t in = offset - r->at, k = r->size - in < size ? r->size - in : size;
        if (r->source < 0) memcpy(to, r->mem + in, (size_t)k);
        else if (!read(read_user, r->source, r->offset + in, to, k)) return false;
        to += k, offset += k, size -= k;
    }
    return true;
}
void cm_pack_free(CmPack *pack) { free(pack); }

typedef struct { Source s; CmPackEntry **out; int n; } List;
static void list_run(Cm *c, void *arg) {
    List *l = arg;
    Tables t;
    if (!tables_read(c, &l->s, &t)) return;
    CmPackEntry *v = malloc(sizeof *v * (size_t)(t.n ? t.n : 1));
    if (!v) return;
    for (int i = 0; i < t.n; i++) {
        const uint8_t *e = entry_of(&t, i);
        v[i] = (CmPackEntry){hash_of(&t, i), cm_r64(e + 16), cm_r32(e + 4), cm_r32(e + 8), cm_r16(e), cm_r16(e + 2)};
    }
    *l->out = v;
    l->n = t.n;
}
int cm_pack_list(uint64_t pack_size, CmReadFn read, void *read_user, int source, CmPackEntry **out) {
    List l = {{read, read_user, source, pack_size}, out, -1};
    *out = NULL;
    return cm_with_arena("", NULL, list_run, &l) ? l.n : -1;
}
