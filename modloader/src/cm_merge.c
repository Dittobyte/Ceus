// The merge engine's frame: which kind a file is, the arena, notes and conflicts, and the two kinds that work for any file (text by
// lines, everything else by bytes). The other kinds have a file each.
#include "cm_merge_int.h"

#include "mt_internal.h"

#ifdef CM_TEST_FORCE            // the tests: write even an unchanged file anew, to check the writers
extern int g_cm_force;
#else
enum { g_cm_force = 0 };
#endif

// ---------------------------------------------------------------- memory

struct CmBlock { CmBlock *next; uint64_t used, size; };
enum { BLOCK_HEAD = (sizeof(CmBlock) + 15) / 16 * 16, BLOCK = 1 << 16 };

void *cm_alloc(Cm *c, uint64_t n) {
    if (n > SIZE_MAX / 2) longjmp(c->oom, 1);
    n = cm_up(n ? n : 1, 16);
    CmBlock *b = c->blocks;
    if (!b || b->size - b->used < n) {
        const uint64_t size = n > BLOCK / 4 ? n : BLOCK;
        b = calloc(1, (size_t)(BLOCK_HEAD + size));
        if (!b) longjmp(c->oom, 1);
        b->size = size;
        if (n > BLOCK / 4 && c->blocks) b->next = c->blocks->next, c->blocks->next = b;   // (the open block stays in front)
        else b->next = c->blocks, c->blocks = b;
    }
    uint8_t *p = (uint8_t *)b + BLOCK_HEAD + b->used;
    b->used += n;
    return p;
}

static void arena_free(Cm *c) {
    for (CmBlock *b = c->blocks, *next; b; b = next) next = b->next, free(b);
    for (int i = 0; i < c->n_tomls; i++) mt_toml_free(c->tomls[i]);
    free(c->tomls);
}

static char *vfmt(Cm *c, const char *fmt, va_list ap) {
    va_list again;
    va_copy(again, ap);
    const int n = vsnprintf(NULL, 0, fmt, ap);
    char *s = cm_alloc(c, (uint64_t)(n < 0 ? 0 : n) + 1);
    if (n > 0) vsnprintf(s, (size_t)n + 1, fmt, again);
    va_end(again);
    return s;
}
char *cm_fmt(Cm *c, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *s = vfmt(c, fmt, ap);
    va_end(ap);
    return s;
}

void cm_note(Cm *c, const char *mod, const char *fmt, ...) {
    if (!c->host || !c->host->note) return;
    va_list ap;
    va_start(ap, fmt);
    char *s = vfmt(c, fmt, ap);
    va_end(ap);
    c->host->note(c->host->user, mod ? mod : "?", s);
}
void cm_conflict(Cm *c, const char *what, const char *winner, const char *loser) {
    if (c->host && c->host->conflict) c->host->conflict(c->host->user, &(CmConflict){c->path, what, winner, loser});
}
bool cm_other(Cm *c, int who, const char *path, CmBlob *out) {
    *out = (CmBlob){0};
    return c->host && c->host->other && c->host->other(c->host->user, who, path, out) && out->data;
}

void cm_put(Cm *c, CmBuf *b, const void *p, uint64_t n) {
    if (!n) return;
    if (n > b->cap - b->n) {
        const uint64_t cap = (b->n + n) * 2 + 64;
        uint8_t *grown = cm_alloc(c, cap);
        if (b->n) memcpy(grown, b->p, (size_t)b->n);
        b->p = grown;
        b->cap = cap;
    }
    if (p) memcpy(b->p + b->n, p, (size_t)n);
    else memset(b->p + b->n, 0, (size_t)n);
    b->n += n;
}
void cm_align(Cm *c, CmBuf *b, uint64_t to) { cm_put(c, b, NULL, cm_up(b->n, to) - b->n); }
void cm_put_str(Cm *c, CmBuf *b, const char *s) { cm_put(c, b, s, strlen(s)); }
void cm_put_quoted(Cm *c, CmBuf *b, const char *s, uint64_t n) {
    cm_put_str(c, b, "\"");
    for (uint64_t i = 0; i < n; i++) {
        const uint8_t ch = (uint8_t)s[i];
        if (ch == '"' || ch == '\\') cm_put(c, b, (char[]){'\\', (char)ch}, 2);
        else if (ch == '\n') cm_put_str(c, b, "\\n");
        else if (ch < 0x20 || ch == 0x7F) cm_put_str(c, b, cm_fmt(c, "\\u%04X", ch));
        else cm_put(c, b, &s[i], 1);
    }
    cm_put_str(c, b, "\"");
}

// ---------------------------------------------------------------- names, values

uint64_t cm_hash(const void *p, uint64_t n) {
    uint64_t h = 0xCBF29CE484222645ull;   // (the engine's own start value, not the usual one)
    for (uint64_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 0x100000001B3ull;
    return h;
}
uint64_t cm_path_hash(const char *path) { return cm_hash(path, strlen(path)); }

bool cm_ends(const char *s, const char *end) {
    const size_t n = strlen(s), k = strlen(end);
    return n >= k && !strcmp(s + n - k, end);
}

void cm_map_init(Cm *c, CmMap *m, uint32_t expect) {
    m->cap = 16;
    while (m->cap < expect * 2ull && m->cap < 1u << 30) m->cap *= 2;
    m->n = 0;
    m->slots = cm_alloc(c, sizeof(CmSlot) * (uint64_t)m->cap);
}
static CmSlot *map_slot(const CmMap *m, const void *key, uint32_t len, uint32_t extra) {
    uint32_t i = (uint32_t)((cm_hash(key, len) + extra * 0x9E3779B97F4A7C15ull) >> 20);
    for (;; i++) {
        CmSlot *s = &m->slots[i & (m->cap - 1)];
        if (!s->key || (s->len == len && s->extra == extra && !memcmp(s->key, key, len))) return s;
    }
}
int cm_map_get(const CmMap *m, const void *key, uint32_t len, uint32_t extra) {
    const CmSlot *s = map_slot(m, key, len, extra);
    return s->key ? s->value : -1;
}
void cm_map_put(Cm *c, CmMap *m, const void *key, uint32_t len, uint32_t extra, int value) {
    if (m->n * 2 >= m->cap) {
        CmMap bigger;
        cm_map_init(c, &bigger, m->cap);
        for (uint32_t i = 0; i < m->cap; i++) {
            const CmSlot *s = &m->slots[i];
            if (s->key) *map_slot(&bigger, s->key, s->len, s->extra) = *s;
        }
        bigger.n = m->n;
        *m = bigger;
    }
    CmSlot *s = map_slot(m, key, len, extra);
    if (!s->key) m->n++;
    *s = (CmSlot){key, len, extra, value};
}

bool cm_same(const CmCell *cell, const void *p, uint64_t n) { return cell->n == n && (!n || !memcmp(cell->p, p, (size_t)n)); }

// The later mod wins. Setting what is there already is never a conflict.
void cm_set(Cm *c, CmCell *cell, const void *p, uint64_t n, const char *by, const char *what) {
    if (cm_same(cell, p, n)) {
        if (!cell->by) cell->by = by;
        return;
    }
    if (cell->by && strcmp(cell->by, by)) cm_conflict(c, what, by, cell->by);
    *cell = (CmCell){p, n, by};
}

// ---------------------------------------------------------------- changes files

// The reader calls itself for nested arrays and inline tables and looks keys up one by one: both are limited here, before it runs.
static const char *changes_too_much(const char *s) {
    int depth = 0, keys = 0;
    for (; *s; s++) {
        if (*s == '#') {
            while (*s && *s != '\n') s++;
            if (!*s) break;
        } else if (*s == '"' || *s == '\'') {
            const char q = *s;
            const bool multi = s[1] == q && s[2] == q;
            for (s += multi ? 3 : 1; *s; s++) {
                if (*s == '\\' && q == '"') { if (!*++s) break; continue; }
                if (*s == q && (!multi || (s[1] == q && s[2] == q))) break;
                if (*s == '\n' && !multi) break;
            }
            if (!*s) break;
            if (multi) s += 2;
        } else if (*s == '[' || *s == '{') {
            if (++depth > 32) return "too many brackets inside each other";
        } else if (*s == ']' || *s == '}') {
            if (depth) depth--;
        } else if (*s == '=' && ++keys > 30000) return "more than 30000 values";
        else if (*s == '.' && ++keys > 30000) return "too many dots";
    }
    return NULL;
}

const struct MtToml *cm_changes(Cm *c, const CmInput *in, bool quiet) {
    char err[256] = "";
    MtToml *t = NULL;
    if (in->data.size > 4u << 20) snprintf(err, sizeof err, "larger than 4 MB");
    else if (in->data.size && memchr(in->data.data, 0, (size_t)in->data.size)) snprintf(err, sizeof err, "not a text file");
    else {
        char *text = cm_alloc(c, in->data.size + 1);
        if (in->data.size) memcpy(text, in->data.data, (size_t)in->data.size);
        const char *much = changes_too_much(text);
        MtToml **grown = realloc(c->tomls, sizeof *grown * (size_t)(c->n_tomls + 1));
        if (!grown) longjmp(c->oom, 1);
        c->tomls = grown;
        if (much) snprintf(err, sizeof err, "%s", much);
        else if ((t = mt_toml_parse(text, err, sizeof err))) c->tomls[c->n_tomls++] = t;
    }
    if (!t && !quiet) cm_note(c, in->mod, "the changes file can't be read: %s. It is left out.", err);
    return t;
}

// ---------------------------------------------------------------- text, by lines

static bool text_is(const char *path) {
    static const char *const k_ends[] = {".lua", ".toml", ".json", ".txt", ".xml", ".csv", ".tsv", ".ini", ".cfg", ".md", ".yaml", ".yml"};
    for (size_t i = 0; i < sizeof k_ends / sizeof *k_ends; i++)
        if (cm_ends(path, k_ends[i])) return true;
    return false;
}
static bool text_valid(Cm *c, const char *path, CmBlob b) {
    (void)c, (void)path;
    return !b.size || !memchr(b.data, 0, (size_t)b.size);
}

typedef struct { const uint8_t *p; uint32_t n; uint32_t hash; } Line;
typedef struct { Line *v; int n; } Lines;
// a: replaced lines of the original, b: the mod's lines instead
typedef struct { int a0, a1, b0, b1; const Lines *from; const char *by; } Hunk;
typedef struct { Hunk *v; int n; } Hunks;

static Lines split_lines(Cm *c, CmBlob b) {
    uint64_t n = 0;
    for (uint64_t i = 0; i < b.size; i++) n += b.data[i] == '\n';
    Lines l = {cm_alloc(c, sizeof(Line) * (n + 1)), 0};
    for (uint64_t at = 0; at < b.size;) {
        const uint8_t *nl = memchr(b.data + at, '\n', (size_t)(b.size - at));
        const uint64_t end = nl ? (uint64_t)(nl - b.data) + 1 : b.size;
        l.v[l.n++] = (Line){b.data + at, (uint32_t)(end - at), (uint32_t)(cm_hash(b.data + at, end - at) >> 16)};
        at = end;
    }
    return l;
}
static bool line_eq(const Line *a, const Line *b) { return a->hash == b->hash && a->n == b->n && !memcmp(a->p, b->p, a->n); }

// The differences between the original and a mod's text (Myers). Two texts with little in common: one difference.
static Hunks diff_lines(Cm *c, const Lines *a, const Lines *b, const char *by) {
    int from = 0, ea = a->n, eb = b->n;
    while (from < ea && from < eb && line_eq(&a->v[from], &b->v[from])) from++;
    while (ea > from && eb > from && line_eq(&a->v[ea - 1], &b->v[eb - 1])) ea--, eb--;
    const int n = ea - from, m = eb - from;
    Hunks h = {0};
    if (!n && !m) return h;
    const Line *x = a->v + from, *y = b->v + from;
    enum { MAX_D = 1500 };
    const int max = n + m < MAX_D ? n + m : MAX_D;
    int **trace = cm_alloc(c, sizeof *trace * (uint64_t)(max + 1)), *v = cm_alloc(c, sizeof *v * (uint64_t)(2 * max + 3)), d;
    int *mid = v + max + 1;
    bool found = false;
    for (d = 0; n && m && d <= max && !found; d++) {
        trace[d] = cm_alloc(c, sizeof *v * (uint64_t)(2 * d + 3));   // v before this step, for -d-1 .. d+1
        memcpy(trace[d], mid - d - 1, sizeof *v * (size_t)(2 * d + 3));
        for (int k = -d; k <= d; k += 2) {
            int i = k == -d || (k != d && mid[k - 1] < mid[k + 1]) ? mid[k + 1] : mid[k - 1] + 1, j = i - k;
            while (i < n && j < m && line_eq(&x[i], &y[j])) i++, j++;
            mid[k] = i;
            if (i >= n && j >= m) { found = true; break; }
        }
    }
    if (!found) {
        h.v = cm_alloc(c, sizeof *h.v);
        h.v[h.n++] = (Hunk){from, ea, from, eb, b, by};
        return h;
    }
    // back from the end: each step is one line removed or added; steps that touch are one difference
    h.v = cm_alloc(c, sizeof *h.v * (uint64_t)d);
    int i = n, j = m;
    for (d--; d > 0; d--) {
        const int *t = trace[d] + d + 1, k = i - j;
        const bool down = k == -d || (k != d && t[k - 1] < t[k + 1]);
        const int pk = down ? k + 1 : k - 1, pi = t[pk], pj = pi - pk;
        const int i1 = down ? pi : pi + 1, j1 = down ? pj + 1 : pj;   // after the step; then come equal lines up to i, j
        Hunk *last = h.n ? &h.v[h.n - 1] : NULL;
        if (last && last->a0 == from + i1 && last->b0 == from + j1) last->a0 = from + pi, last->b0 = from + pj;
        else h.v[h.n++] = (Hunk){from + pi, from + i1, from + pj, from + j1, b, by};
        i = pi, j = pj;
    }
    for (int l = 0, r = h.n - 1; l < r; l++, r--) { const Hunk t = h.v[l]; h.v[l] = h.v[r]; h.v[r] = t; }
    return h;
}

static bool hunk_eq(const Hunk *a, const Hunk *b) {
    if (a->a0 != b->a0 || a->a1 != b->a1 || a->b1 - a->b0 != b->b1 - b->b0) return false;
    for (int i = 0; i < a->b1 - a->b0; i++)
        if (!line_eq(&a->from->v[a->b0 + i], &b->from->v[b->b0 + i])) return false;
    return true;
}

static void any_merge(Cm *c, CmBlob *out);

static void text_merge(Cm *c, CmBlob *out) {
    if (c->base_by) { any_merge(c, out); return; }   // (no original: which lines are whose can't be known)
    const Lines a = split_lines(c, c->base);
    Hunks all = {0};
    for (int m = 0; m < c->n; m++) {
        const char *by = c->in[m].mod;
        Lines *b = cm_alloc(c, sizeof *b);
        *b = split_lines(c, c->in[m].data);
        const Hunks h = diff_lines(c, &a, b, by);
        Hunks sum = {cm_alloc(c, sizeof *sum.v * (uint64_t)(all.n + h.n)), 0};
        bool clash = false;
        for (int i = 0, j = 0; (i < all.n || j < h.n) && !clash;) {
            const Hunk *p = i < all.n ? &all.v[i] : NULL, *q = j < h.n ? &h.v[j] : NULL;
            if (p && q && hunk_eq(p, q)) sum.v[sum.n++] = *p, i++, j++;
            else if (p && q && p->a0 <= q->a1 && q->a0 <= p->a1) clash = true;   // (touching counts: the order would be a guess)
            else if (!q || (p && p->a0 < q->a0)) sum.v[sum.n++] = *p, i++;
            else sum.v[sum.n++] = *q, j++;
        }
        if (clash) {
            for (int i = 0; i < all.n; i++) {
                bool told = !strcmp(all.v[i].by, by);
                for (int j = 0; j < i && !told; j++) told = !strcmp(all.v[j].by, all.v[i].by);
                if (!told) cm_conflict(c, "the whole file", by, all.v[i].by);
            }
            all = h;
        } else all = sum;
    }
    CmBuf o = {0};
    int at = 0;
    for (int i = 0; i < all.n; i++) {
        const Hunk *h = &all.v[i];
        for (; at < h->a0; at++) cm_put(c, &o, a.v[at].p, a.v[at].n);
        for (int j = h->b0; j < h->b1; j++) cm_put(c, &o, h->from->v[j].p, h->from->v[j].n);
        at = h->a1;
    }
    for (; at < a.n; at++) cm_put(c, &o, a.v[at].p, a.v[at].n);
    *out = (CmBlob){o.p, o.n};
}

// ---------------------------------------------------------------- any other file, by bytes

static bool any_valid(Cm *c, const char *path, CmBlob b) { return (void)c, (void)path, (void)b, true; }

// Files of the original's size whose changes are in different places are put together, in steps of 4 bytes: two mods that change
// parts of the same number are a conflict, not a mixture. Otherwise the last one is used whole.
static void any_merge(Cm *c, CmBlob *out) {
    const CmBlob a = c->base;
    const uint64_t words = cm_up(a.size, 4) / 4;
    uint8_t *cur = NULL;
    bool *changed = NULL;                            // the steps some mod changed
    CmBlob now = a;
    bool *alive = cm_alloc(c, (uint64_t)c->n + 1);   // whose changes are in `now`; 0: the first mod's file as base
    alive[0] = c->base_by != NULL;
    const bool parts = !c->base_by;
    for (int m = 0; m < c->n; m++) {
        const CmBlob b = c->in[m].data;
        bool clash = !parts || b.size != a.size || now.size != a.size;
        if (!clash && !cur) {
            cur = cm_alloc(c, a.size);
            changed = cm_alloc(c, words);
            memcpy(cur, a.data, (size_t)a.size);
        }
        for (uint64_t w = 0; w < words && !clash; w++) {
            const uint64_t at = w * 4, k = a.size - at < 4 ? a.size - at : 4;
            clash = changed[w] && memcmp(b.data + at, a.data + at, (size_t)k) && memcmp(b.data + at, cur + at, (size_t)k);
        }
        if (clash) {
            for (int i = 0; i <= m; i++) {
                if (!alive[i]) continue;
                const char *loser = i ? c->in[i - 1].mod : c->base_by;
                if (strcmp(loser, c->in[m].mod) && !(now.size == b.size && !memcmp(now.data, b.data, (size_t)b.size)))
                    cm_conflict(c, "the whole file", c->in[m].mod, loser);
                alive[i] = false;
            }
            if (b.size == a.size && parts) {
                if (!cur) cur = cm_alloc(c, a.size), changed = cm_alloc(c, words);
                memcpy(cur, a.data, (size_t)a.size);
                memset(changed, 0, (size_t)words);
            } else {
                now = b;
                alive[m + 1] = true;
                continue;
            }
        }
        for (uint64_t w = 0; w < words; w++) {
            const uint64_t at = w * 4, k = a.size - at < 4 ? a.size - at : 4;
            if (!memcmp(b.data + at, a.data + at, (size_t)k)) continue;
            memcpy(cur + at, b.data + at, (size_t)k);
            changed[w] = true;
        }
        now = (CmBlob){cur, a.size};
        alive[m + 1] = true;
    }
    *out = now;
}

// ---------------------------------------------------------------- the kinds

static const CmKind k_kinds[] = {
    {"settings", cm_config_is, cm_config_valid, cm_config_merge, cm_config_show, NULL, true, true},
    {"messages", cm_message_is, cm_message_valid, cm_message_merge, cm_message_show, cm_message_settled, true, true},
    {"message labels", cm_labels_is, cm_labels_valid, cm_labels_merge, NULL, NULL, true, true},
    {"archive", NULL, cm_sarc_valid, cm_sarc_merge, NULL, NULL, false, true},
    {"text", text_is, text_valid, text_merge, NULL, NULL, false, false},
    {"any", NULL, any_valid, any_merge, NULL, NULL, false, false},
};
static const CmKind *kind_of(Cm *c, const char *path, CmBlob b) {
    for (const CmKind *k = k_kinds;; k++)
        if ((!k->is || k->is(path)) && k->valid(c, path, b)) return k;   // (the last one takes everything)
}

typedef struct { const CmInput *in; int n; CmBlob original; uint8_t **out; uint64_t *out_size; int result; } Job;

static void merge_run(Cm *c, void *arg) {
    Job *job = arg;
    CmInput *in = cm_alloc(c, sizeof *in * (uint64_t)job->n);
    int *who = cm_alloc(c, sizeof *who * (uint64_t)job->n), n = 0, files = 0, changes = 0;
    static const uint8_t k_empty[1] = {0};
    c->base = job->original;
    if (c->base.data && !c->base.size) c->base.data = k_empty;
    for (int i = 0; i < job->n; i++) {
        in[n] = job->in[i], who[n] = i;
        if (!in[n].mod) in[n].mod = "?";
        if (!in[n].data.size) in[n].data.data = k_empty;
        if (!in[n].data.data || (in[n].kind != CM_FILE && in[n].kind != CM_CHANGES)) continue;
        if (in[n].kind == CM_FILE && !c->base.data) {   // no original: the first mod's file is what others are compared with
            c->base = in[n].data;
            c->base_by = in[n].mod;
            continue;
        }
        if (in[n].kind == CM_FILE && in[n].data.size == c->base.size && !memcmp(in[n].data.data, c->base.data, (size_t)c->base.size)) continue;
        n++;
    }
    c->in = in, c->who = who, c->n = n;
    if (!c->base.data) {
        for (int i = 0; i < n; i++) cm_note(c, in[i].mod, "the game has no such file, so the changes file is left out.");
        job->result = CM_NOTHING;
        return;
    }
    const CmKind *kind = kind_of(c, c->path, c->base);
    int keep = 0;
    for (int i = 0; i < n; i++) {
        if (in[i].kind == CM_CHANGES && !kind->changes) {
            cm_note(c, in[i].mod, "changes files don't work here: this kind of file has no names for its values.");
            continue;
        }
        if (in[i].kind == CM_FILE && !kind->valid(c, c->path, in[i].data)) {
            if (kind->own) {
                cm_note(c, in[i].mod, "the file is damaged or not of the kind the game has there. It is left out.");
                continue;
            }
            kind = &k_kinds[sizeof k_kinds / sizeof *k_kinds - 1];   // (a "text" that is none)
        }
        in[i].kind == CM_FILE ? files++ : changes++;
        in[keep] = in[i], who[keep++] = who[i];
    }
    c->n = n = keep;
    CmBlob out = c->base;
    bool same = files > 0 && !changes;   // all bring the same file: that one, as it is
    for (int i = 1; i < n && same; i++) same = in[i].data.size == in[0].data.size && !memcmp(in[i].data.data, in[0].data.data, (size_t)in[0].data.size);
    if (same && c->base_by && strcmp(c->base_by, in[n - 1].mod)) same = false;
    if (same && kind->settled && (n > 1 || !kind->settled(c, 0))) same = false;
    if (same && !g_cm_force) out = in[0].data;
    else if (n || g_cm_force) kind->merge(c, &out);
    uint8_t *copy = malloc(out.size ? (size_t)out.size : 1);
    if (!copy) longjmp(c->oom, 1);
    if (out.size) memcpy(copy, out.data, (size_t)out.size);
    *job->out = copy;
    *job->out_size = out.size;
}

static bool guarded(Cm *c, void (*run)(Cm *c, void *arg), void *arg) {
    if (setjmp(c->oom)) return false;
    run(c, arg);
    return true;
}
static bool with_arena(const char *path, const CmHost *host, int depth, void (*run)(Cm *c, void *arg), void *arg) {
    Cm *c = calloc(1, sizeof *c);
    if (!c) return false;
    c->path = path;
    c->host = host;
    c->depth = depth;
    const bool ok = guarded(c, run, arg);
    arena_free(c);
    free(c);
    return ok;
}
bool cm_with_arena(const char *path, const CmHost *host, void (*run)(Cm *c, void *arg), void *arg) { return with_arena(path, host, 0, run, arg); }

int cm_merge_depth(const char *path, CmBlob original, const CmInput *in, int n, const CmHost *host, int depth, uint8_t **out,
                   uint64_t *out_size) {
    *out = NULL;
    *out_size = 0;
    Job job = {in, n < 0 ? 0 : n, original, out, out_size, CM_OK};
    if (!with_arena(path, host, depth, merge_run, &job)) return CM_NO_MEMORY;
    return job.result;
}
int cm_merge(const char *path, CmBlob original, const CmInput *in, int n, const CmHost *host, uint8_t **out, uint64_t *out_size) {
    return cm_merge_depth(path, original, in, n, host, 0, out, out_size);
}

typedef struct { CmBlob b; bool yes; } Ask;
static void can_run(Cm *c, void *arg) {
    Ask *a = arg;
    a->yes = kind_of(c, c->path, a->b)->own;
}
bool cm_can_merge(const char *path, CmBlob original) {
    Ask a = {original, false};
    return original.data && with_arena(path, NULL, 0, can_run, &a) && a.yes;
}
bool cm_takes_changes(const char *path) { return cm_config_is(path) || cm_message_is(path); }

bool cm_changes_also(const char *path, char *buf, size_t n) {
    const size_t len = strlen(path);
    if (!cm_message_is(path) || len + 1 > n) return false;
    memcpy(buf, path, len + 1);
    memcpy(buf + len - 3, "tbl", 3);
    return true;
}

typedef struct { CmBlob file; uint8_t **out; uint64_t *out_size; int result; } Show;
static void show_run(Cm *c, void *arg) {
    Show *s = arg;
    c->base = s->file;
    const CmKind *kind = kind_of(c, c->path, c->base);
    if (!kind->show) return;
    CmBuf b = {0};
    kind->show(c, &b);
    uint8_t *copy = malloc((size_t)b.n + 1);
    if (!copy) longjmp(c->oom, 1);
    if (b.n) memcpy(copy, b.p, (size_t)b.n);
    copy[b.n] = 0;
    *s->out = copy;
    *s->out_size = b.n;
    s->result = CM_OK;
}
int cm_show(const char *path, CmBlob file, const CmHost *host, uint8_t **out, uint64_t *out_size) {
    Show s = {file, out, out_size, CM_NOTHING};
    *out = NULL;
    *out_size = 0;
    if (!file.data) return CM_NOTHING;
    return with_arena(path, host, 0, show_run, &s) ? s.result : CM_NO_MEMORY;
}
