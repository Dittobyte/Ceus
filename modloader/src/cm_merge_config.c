// The game's settings tables (bin/misc/app_config/*.bin): a FlatBuffer with one list of entries {key, group hash, type, min, max,
// values, comment}. All values are text; "true" is one special character, "false" is empty. Merged by key and value.
// The game's file stays as it is, byte for byte: new texts are added at its end and only the references to them change. So the old
// texts stay beside their keys, where Ceus's draw distance setting looks for them (it then changes a text nobody reads any more: the
// mod's value is the one the game sees).
#include "cm_merge_int.h"

#include "mt_internal.h"

enum { F_KEY, F_GROUP, F_TYPE, F_MIN, F_MAX, F_VALUES, F_COMMENT, N_FIELDS };
enum { MAX_VALUES = 64 };
static const char k_true[] = "\xE3\x80\x87";   // U+3007

typedef struct { const uint8_t *p; uint32_t n; } Str;
typedef struct {
    Str key, comment;
    uint32_t nth;                          // the same key again (it happens in the game's files): 1, 2...
    uint64_t at[N_FIELDS];                 // where each field is in the file; 0: not there
    uint64_t slot, table, values_at;       // the entry's place in the list, the entry, its first value
    uint8_t group[8], type[4];
    int n_values, n_there;                 // n_there: how many the file's own entry has
    CmCell *cells;                         // the values, then min and max
    bool shared;                           // another entry has the same list of values: a change needs its own
    bool anew;                             // to be written as a new entry
} Entry;
typedef struct { CmBlob b; Entry *v; int n; uint64_t list; bool odd; } Config;   // odd: has fields we don't know

static bool follow(CmBlob b, uint64_t at, uint64_t *to) {
    if (!cm_has(b, at, 4)) return false;
    *to = at + cm_r32(b.data + at);
    return *to > at && cm_has(b, *to, 4);
}
static bool text_at(CmBlob b, uint64_t at, Str *s) {
    uint64_t to;
    if (!at) { *s = (Str){(const uint8_t *)"", 0}; return true; }
    if (!follow(b, at, &to)) return false;
    *s = (Str){b.data + to + 4, cm_r32(b.data + to)};
    return cm_has(b, to + 4, s->n);
}
// The places of a table's fields. False: damaged. more: it has fields beyond n.
static bool table_at(CmBlob b, uint64_t at, uint64_t *fields, int n, const uint8_t *sizes, bool *more) {
    if (!cm_has(b, at, 4)) return false;
    const int64_t vt = (int64_t)at - (int32_t)cm_r32(b.data + at);
    if (vt < 0 || !cm_has(b, (uint64_t)vt, 4)) return false;
    const uint32_t len = cm_r16(b.data + vt), size = cm_r16(b.data + vt + 2);
    if (len < 4 || len % 2 || !cm_has(b, (uint64_t)vt, len) || size < 4 || !cm_has(b, at, size)) return false;
    for (int i = 0; i < n; i++) fields[i] = 0;
    for (uint32_t i = 0; i < len / 2 - 2; i++) {
        const uint32_t off = cm_r16(b.data + vt + 4 + 2 * i);
        if (!off) continue;
        if (i >= (uint32_t)n) { *more = true; continue; }
        if (off + sizes[i] > size) return false;
        fields[i] = at + off;
    }
    return true;
}

static bool config_read(Cm *c, CmBlob b, Config *out) {
    static const uint8_t k_root[1] = {4}, k_sizes[N_FIELDS] = {4, 8, 4, 4, 4, 4, 4};
    *out = (Config){.b = b};
    uint64_t root, list_at, list;
    if (b.size > 64u << 20 || !follow(b, 0, &root) || !table_at(b, root, &list_at, 1, k_root, &out->odd) || !list_at
        || !follow(b, list_at, &list)) return false;
    const uint32_t n = cm_r32(b.data + list);
    if (!cm_has(b, list + 4, n * 4ull)) return false;
    out->v = cm_alloc(c, sizeof(Entry) * (uint64_t)n);
    out->n = (int)n;
    out->list = list;
    uint64_t budget = b.size * 16 + 4096;       // (a damaged file may use the same bytes for everything)
    CmMap keys, lists;
    cm_map_init(c, &keys, n);
    cm_map_init(c, &lists, n);
    for (uint32_t i = 0; i < n; i++) {
        Entry *e = &out->v[i];
        e->slot = list + 4 + 4ull * i;
        uint64_t values = 0;
        if (!follow(b, e->slot, &e->table) || !table_at(b, e->table, e->at, N_FIELDS, k_sizes, &out->odd) || !e->at[F_KEY]
            || !text_at(b, e->at[F_KEY], &e->key) || !text_at(b, e->at[F_COMMENT], &e->comment)) return false;
        if (e->at[F_VALUES]) {
            if (!follow(b, e->at[F_VALUES], &values)) return false;
            const uint32_t nv = cm_r32(b.data + values);
            if (nv > MAX_VALUES || !cm_has(b, values + 4, nv * 4ull)) return false;
            e->n_values = e->n_there = (int)nv;
            e->values_at = values + 4;
        }
        if (e->at[F_GROUP]) memcpy(e->group, b.data + e->at[F_GROUP], 8);
        if (e->at[F_TYPE]) memcpy(e->type, b.data + e->at[F_TYPE], 4);
        e->cells = cm_alloc(c, sizeof(CmCell) * (uint64_t)(e->n_values + 2));
        uint64_t used = 64 + e->key.n + e->comment.n;
        for (int k = 0; k < e->n_values + 2; k++) {
            Str s;
            const uint64_t at = k < e->n_values ? e->values_at + 4ull * (uint64_t)k : e->at[k == e->n_values ? F_MIN : F_MAX];
            if (!text_at(b, at, &s)) return false;
            e->cells[k] = (CmCell){s.p, s.n, NULL};
            used += s.n;
        }
        if (used > budget) return false;
        budget -= used;
        const uint64_t *list_of = e->values_at ? &e->values_at : &e->table;
        const int twin = cm_map_get(&lists, list_of, 8, 0);
        if (twin >= 0) e->shared = out->v[twin].shared = true;
        else cm_map_put(c, &lists, list_of, 8, 0, (int)i);
        const int before = cm_map_get(&keys, e->key.p, e->key.n, 0);
        e->nth = before < 0 ? 1 : out->v[before].nth + 1;
        cm_map_put(c, &keys, e->key.p, e->key.n, 0, (int)i);
    }
    return true;
}

bool cm_config_is(const char *path) {
    return !strncmp(path, "bin/misc/app_config/", 20) && cm_ends(path, ".bin") && !cm_ends(path, "/app_config_list.bin");
}
bool cm_config_valid(Cm *c, const char *path, CmBlob b) {
    Config f;
    (void)path;
    return config_read(c, b, &f);
}

static const char *value_name(Cm *c, const Entry *e, int k) {
    const char *key = cm_fmt(c, "%.*s", (int)(e->key.n > 200 ? 200 : e->key.n), (const char *)e->key.p);
    if (e->nth > 1) key = cm_fmt(c, "%s (%u)", key, (unsigned)e->nth);
    return k >= e->n_values ? cm_fmt(c, "%s (%s)", key, k == e->n_values ? "min" : "max") : k ? cm_fmt(c, "%s (value %d)", key, k + 1) : key;
}

// The shortest text that is this number, without an exponent (the game's reader is not known to take one)
static const char *number_text(Cm *c, double d) {
    if (!(d > -1e15 && d < 1e15)) return NULL;
    for (int digits = 1; digits <= 20; digits++) {
        char *s = mt_num_c(cm_fmt(c, "%%.%df", digits), d), *end;
        const bool exact = mt_strtod_c(s, &end) == d;
        const char *kept = exact || digits == 20 ? cm_fmt(c, "%s", s) : NULL;
        free(s);
        if (kept) return !strcmp(kept, "-0.0") || !strcmp(kept, "0.0") ? "0" : cm_ends(kept, ".0") ? cm_fmt(c, "%.*s", (int)strlen(kept) - 2, kept) : kept;
    }
    return NULL;
}
static const char *value_text(Cm *c, const MtToml *t) {
    switch (t->type) {
    case MT_T_STRING: return t->s;
    case MT_T_INT: return cm_fmt(c, "%lld", (long long)t->i);
    case MT_T_FLOAT: return number_text(c, t->f);
    case MT_T_BOOL: return t->b ? k_true : "";
    default: return NULL;
    }
}

static void apply_changes(Cm *c, Config *f, const CmMap *keys, const CmInput *in) {
    const MtToml *t = cm_changes(c, in, false);
    for (int i = 0; t && i < t->n; i++) {
        const char *key = t->keys[i];
        const MtToml *v = t->items[i];
        int at = cm_map_get(keys, key, (uint32_t)strlen(key), 1);
        if (at < 0) {
            cm_note(c, in->mod, "there is no setting \"%s\" (line %d of the changes file). It is left out.", key, v->line);
            continue;
        }
        const int n = v->type == MT_T_ARRAY ? v->n : 1;
        for (uint32_t nth = 2; at >= 0; nth++) {       // (a key that is there twice: both)
            Entry *e = &f->v[at];
            if (n > e->n_values) cm_note(c, in->mod, "\"%s\" has only %d values. The rest is left out.", key, e->n_values);
            for (int k = 0; k < n && k < e->n_values; k++) {
                const char *text = value_text(c, v->type == MT_T_ARRAY ? v->items[k] : v);
                if (text) cm_set(c, &e->cells[k], text, strlen(text), in->mod, value_name(c, e, k));
                else cm_note(c, in->mod, "\"%s\" needs a number, a text, true or false. It is left out.", key);
            }
            at = cm_map_get(keys, key, (uint32_t)strlen(key), nth);
        }
    }
}

static void put_text(Cm *c, CmBuf *o, uint64_t ref, const void *p, uint64_t n) {   // a text at the end, and the reference to it
    cm_align(c, o, 4);
    cm_w32(o->p + ref, (uint32_t)(o->n - ref));
    uint8_t len[4];
    cm_w32(len, (uint32_t)n);
    cm_put(c, o, len, 4);
    cm_put(c, o, p, n);
    cm_put(c, o, NULL, 1);
}

// A whole entry at the end of the file
static void put_entry(Cm *c, CmBuf *o, uint64_t slot, const Entry *e) {
    static const uint8_t k_vt[] = {18, 0, 40, 0, 4, 0, 32, 0, 8, 0, 12, 0, 16, 0, 20, 0, 24, 0};   // the size and each field's place
    cm_align(c, o, 8);
    const uint64_t vt = o->n;
    cm_put(c, o, k_vt, sizeof k_vt);
    cm_align(c, o, 8);
    const uint64_t at = o->n;
    cm_put(c, o, NULL, 40);
    cm_w32(o->p + slot, (uint32_t)(at - slot));
    cm_w32(o->p + at, (uint32_t)(at - vt));
    memcpy(o->p + at + 8, e->type, 4);
    memcpy(o->p + at + 32, e->group, 8);
    cm_align(c, o, 4);
    const uint64_t values = o->n;
    cm_put(c, o, NULL, 4 + 4ull * (uint64_t)e->n_values);
    cm_w32(o->p + at + 20, (uint32_t)(values - (at + 20)));
    cm_w32(o->p + values, (uint32_t)e->n_values);
    for (int k = 0; k < e->n_values; k++) put_text(c, o, values + 4 + 4ull * (uint64_t)k, e->cells[k].p, e->cells[k].n);
    put_text(c, o, at + 24, e->comment.p, e->comment.n);
    put_text(c, o, at + 16, e->cells[e->n_values + 1].p, e->cells[e->n_values + 1].n);
    put_text(c, o, at + 12, e->cells[e->n_values].p, e->cells[e->n_values].n);
    put_text(c, o, at + 4, e->key.p, e->key.n);
}

// Room for more entries at the end of the list. Everything behind it moves, so the distances across that point grow.
static void grow_list(Cm *c, const Config *f, CmBuf *o, int there, int more) {
    const uint64_t cut = f->list + 4 + 4ull * (uint64_t)there, by = cm_up(4ull * (uint64_t)more, 8);   // (8: keeps every alignment)
    cm_put(c, o, f->b.data, cut);
    cm_put(c, o, NULL, by);
    cm_put(c, o, f->b.data + cut, f->b.size - cut);
    cm_w32(o->p + f->list, (uint32_t)(there + more));
#define AT(x) ((x) >= cut ? (x) + by : (x))
#define FIX(ref) do { const uint64_t r_ = (ref), t_ = r_ + cm_r32(f->b.data + r_); cm_w32(o->p + AT(r_), (uint32_t)(AT(t_) - AT(r_))); } while (0)
    const uint64_t root = cm_r32(f->b.data), root_vt = (uint64_t)((int64_t)root - (int32_t)cm_r32(f->b.data + root));
    cm_w32(o->p + root, (uint32_t)((int64_t)root - (int64_t)AT(root_vt)));   // (the root is always before the list)
    for (int i = 0; i < there; i++) {
        const Entry *e = &f->v[i];
        FIX(e->slot);
        const uint64_t vt = (uint64_t)((int64_t)e->table - (int32_t)cm_r32(f->b.data + e->table));
        cm_w32(o->p + AT(e->table), (uint32_t)((int64_t)AT(e->table) - (int64_t)AT(vt)));
        for (int k = 0; k < N_FIELDS; k++)
            if (e->at[k] && k != F_GROUP && k != F_TYPE) FIX(e->at[k]);
        for (int k = 0; k < e->n_there; k++) FIX(e->values_at + 4ull * (uint64_t)k);
    }
#undef FIX
#undef AT
}

void cm_config_merge(Cm *c, CmBlob *out) {
    Config f;
    if (!config_read(c, c->base, &f)) return;
    CmMap keys;
    cm_map_init(c, &keys, (uint32_t)f.n);
    for (int i = 0; i < f.n; i++) {
        Entry *e = &f.v[i];
        cm_map_put(c, &keys, e->key.p, e->key.n, e->nth, i);
        for (int k = 0; k < e->n_values + 2; k++) e->cells[k].by = c->base_by;
    }
    const int n_base = f.n;
    int cap = f.n;
    for (int m = 0; m < c->n; m++) {
        const CmInput *in = &c->in[m];
        if (in->kind == CM_CHANGES) { apply_changes(c, &f, &keys, in); continue; }
        Config g;
        if (!config_read(c, in->data, &g)) continue;
        for (int i = 0; i < g.n; i++) {
            Entry *x = &g.v[i];
            int at = cm_map_get(&keys, x->key.p, x->key.n, x->nth);
            if (at < 0) {                  // a new setting
                if (f.odd) { cm_note(c, in->mod, "a new setting can't be added to this file."); break; }
                if (f.n == cap) {
                    Entry *grown = cm_alloc(c, sizeof(Entry) * (uint64_t)(cap = cap * 2 + 16));
                    memcpy(grown, f.v, sizeof(Entry) * (size_t)f.n);
                    f.v = grown;
                }
                for (int k = 0; k < x->n_values + 2; k++) x->cells[k].by = in->mod;
                f.v[f.n] = *x;
                cm_map_put(c, &keys, x->key.p, x->key.n, x->nth, f.n++);
                continue;
            }
            Entry *e = &f.v[at];
            if (x->n_values != e->n_values) {   // another number of values: the entry as a whole
                bool mine = true;
                const char *by = NULL;
                for (int k = 0; k < e->n_values + 2; k++)
                    if (e->cells[k].by && strcmp(e->cells[k].by, in->mod)) mine = false, by = e->cells[k].by;
                if (!mine) cm_conflict(c, value_name(c, e, 0), in->mod, by);
                e->cells = x->cells;
                e->n_values = x->n_values;
                e->anew = true;
                for (int k = 0; k < e->n_values + 2; k++) e->cells[k].by = in->mod;
                continue;
            }
            // what this mod changed: different from the original (which may have been changed by another mod meanwhile)
            const Entry *o = NULL;
            Entry was;
            if (at < n_base && !e->anew) {
                was = *e;
                o = &was;
            }
            for (int k = 0; k < x->n_values + 2; k++) {
                if (o) {
                    Str s;
                    const uint64_t ref = k < o->n_values ? o->values_at + 4ull * (uint64_t)k : o->at[k == o->n_values ? F_MIN : F_MAX];
                    if (text_at(f.b, ref, &s) && s.n == x->cells[k].n && (!s.n || !memcmp(s.p, x->cells[k].p, s.n))) continue;
                }
                cm_set(c, &e->cells[k], x->cells[k].p, x->cells[k].n, in->mod, value_name(c, e, k));
            }
        }
    }
    CmBuf o = {0};
    const int more = f.n - n_base;
    const uint64_t cut = f.list + 4 + 4ull * (uint64_t)n_base, by = more ? cm_up(4ull * (uint64_t)more, 8) : 0;
    if (more) grow_list(c, &f, &o, n_base, more);
    else cm_put(c, &o, f.b.data, f.b.size);
    for (int i = 0; i < f.n; i++) {
        const Entry *e = &f.v[i];
        if (i >= n_base) { put_entry(c, &o, cut + 4ull * (uint64_t)(i - n_base), e); continue; }
        if (e->anew) { put_entry(c, &o, e->slot, e); continue; }
        for (int k = 0; k < e->n_values + 2; k++) {
            Str s = {0};
            const uint64_t ref = k < e->n_values ? e->values_at + 4ull * (uint64_t)k : e->at[k == e->n_values ? F_MIN : F_MAX];
            if (text_at(f.b, ref, &s) && cm_same(&e->cells[k], s.p, s.n)) continue;
            if (!ref || e->shared) { put_entry(c, &o, e->slot, e); break; }   // (min or max where there was none, a shared list)
            put_text(c, &o, ref >= cut ? ref + by : ref, e->cells[k].p, e->cells[k].n);
        }
    }
    cm_align(c, &o, 4);
    *out = (CmBlob){o.p, o.n};
}

void cm_config_show(Cm *c, CmBuf *out) {
    Config f;
    if (!config_read(c, c->base, &f)) return;
    for (int i = 0; i < f.n; i++) {
        const Entry *e = &f.v[i];
        if (e->nth > 1) continue;
        cm_put_quoted(c, out, (const char *)e->key.p, e->key.n);
        cm_put_str(c, out, " = ");
        int n = e->n_values;
        while (n > 1 && !e->cells[n - 1].n) n--;
        if (n > 1) cm_put_str(c, out, "[");
        for (int k = 0; k < n; k++) {
            const CmCell *v = &e->cells[k];
            if (k) cm_put_str(c, out, ", ");
            if (cm_same(v, k_true, 3)) cm_put_str(c, out, "true");
            else cm_put_quoted(c, out, v->p, v->n);
        }
        if (!n) cm_put_str(c, out, "[]");
        cm_put_str(c, out, n > 1 ? "]" : "");
        const CmCell *lo = &e->cells[e->n_values], *hi = lo + 1;
        if (lo->n || hi->n) cm_put_str(c, out, cm_fmt(c, "   # %.*s to %.*s", (int)(lo->n > 40 ? 40 : lo->n), (const char *)lo->p, (int)(hi->n > 40 ? 40 : hi->n), (const char *)hi->p));
        cm_put_str(c, out, "\n");
    }
}
