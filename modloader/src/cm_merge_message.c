// The game's texts: bin/message/<language>/**.dat (the lines, scrambled) and the .tbl beside it (each line's label). Merged by label,
// so it doesn't matter where in the file a mod's version has a line. New labels go behind the game's own, in both files.
#include "cm_merge_int.h"

#include "mt_internal.h"

typedef struct { const char *p; uint32_t n; const uint8_t *raw; uint32_t raw_n; } Label;   // raw: the whole record in the file
typedef struct { Label *v; int n; } Labels;                 // n: with the end mark, which has no line
typedef struct {
    uint16_t *u;                                            // the characters, unscrambled
    uint32_t n, text;                                       // all, and without the ending zeros
    uint16_t flags;
    const uint8_t *raw;
} Row;
typedef struct { CmBlob b; Row *v; int n; } Rows;

static bool in_language(const char *path) {                 // (grammar and sort_string are other formats)
    return !strncmp(path, "bin/message/", 12) && strncmp(path + 12, "grammar/", 8) && strncmp(path + 12, "sort_string/", 12);
}
bool cm_message_is(const char *path) { return in_language(path) && cm_ends(path, ".dat"); }
bool cm_labels_is(const char *path) { return in_language(path) && cm_ends(path, ".tbl"); }

// ---------------------------------------------------------------- the two formats

static bool labels_read(Cm *c, CmBlob b, Labels *out) {
    if (b.size < 8 || memcmp(b.data, "AHTB", 4)) return false;
    const uint32_t n = cm_r32(b.data + 4);
    if (!n || n > 65536 || n > b.size / 11) return false;
    *out = (Labels){cm_alloc(c, sizeof(Label) * (uint64_t)n), (int)n};
    uint64_t at = 8;
    for (uint32_t i = 0; i < n; i++) {
        if (!cm_has(b, at, 10)) return false;
        const uint32_t len = cm_r16(b.data + at + 8);
        if (!len || !cm_has(b, at + 10, len) || b.data[at + 10 + len - 1]) return false;
        out->v[i] = (Label){(const char *)b.data + at + 10, len - 1, b.data + at, 10 + len};
        at += 10 + len;
    }
    return true;
}

static uint16_t next_key(uint16_t k) { return (uint16_t)(k << 3 | k >> 13); }
static uint16_t line_key(int line) { return (uint16_t)(0x7C89 + (uint32_t)line * 0x2983); }

// Where the text ends: without the zeros at the end, but a code may end with a zero of its own
static uint32_t text_end(const uint16_t *u, uint32_t n) {
    uint32_t end = 0;
    for (uint32_t i = 0; i < n;) {
        if (u[i] == 0x10 && i + 1 < n && u[i + 1] && u[i + 1] <= n - i - 2) end = i += 2u + u[i + 1];
        else if (u[i++]) end = i;
    }
    return end;
}

static bool rows_read(Cm *c, CmBlob b, Rows *out) {
    if (b.size < 20 || cm_r16(b.data) != 1 || cm_r32(b.data + 8) || cm_r32(b.data + 12) != 16) return false;
    const uint32_t n = cm_r16(b.data + 2);
    const CmBlob s = {b.data + 16, b.size - 16};
    if (!cm_has(s, 4, n * 8ull)) return false;
    *out = (Rows){b, cm_alloc(c, sizeof(Row) * (uint64_t)n), (int)n};
    uint64_t budget = b.size * 4;                           // (a damaged file may use the same bytes for every line)
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = s.data + 4 + 8 * i;
        Row *r = &out->v[i];
        r->n = cm_r16(e + 4);
        r->flags = cm_r16(e + 6);
        if (!cm_has(s, cm_r32(e), r->n * 2ull) || r->n * 2ull > budget) return false;
        budget -= r->n * 2ull;
        r->raw = s.data + cm_r32(e);
        r->u = cm_alloc(c, r->n * 2ull);
        uint16_t key = line_key((int)i);
        for (uint32_t k = 0; k < r->n; k++, key = next_key(key)) r->u[k] = cm_r16(r->raw + 2 * k) ^ key;
        r->text = text_end(r->u, r->n);
    }
    return true;
}

bool cm_message_valid(Cm *c, const char *path, CmBlob b) { Rows r; (void)path; return rows_read(c, b, &r); }
bool cm_labels_valid(Cm *c, const char *path, CmBlob b) { Labels l; (void)path; return labels_read(c, b, &l); }

static const char *labels_path(Cm *c, const char *path) { return cm_fmt(c, "%.*stbl", (int)strlen(path) - 3, path); }
static bool labels_of(Cm *c, int who, int lines, Labels *out) {   // lines < 0: any number
    CmBlob b;
    return cm_other(c, who, labels_path(c, c->path), &b) && labels_read(c, b, out) && (lines < 0 || out->n == lines + 1);
}
static void labels_map(Cm *c, CmMap *m, const Labels *l) {
    cm_map_init(c, m, (uint32_t)l->n);
    for (int i = 0; i < l->n - 1; i++)
        if (cm_map_get(m, l->v[i].p, l->v[i].n, 0) < 0) cm_map_put(c, m, l->v[i].p, l->v[i].n, 0, i);
}

// ---------------------------------------------------------------- a text as people write it
// {0114 0000}: one of the game's codes (0x0010, how many, then these numbers). {=0007}: that character as it is. {{: a "{".

static int hex4(const char **s) {
    int v = 0, k = 0;
    for (; k < 4; k++) {
        const char ch = (*s)[k];
        const int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = v * 16 + d;
    }
    *s += 4;
    return v;
}

// NULL: *why says what is wrong with the text
static uint16_t *text_encode(Cm *c, const char *s, uint32_t *n, const char **why) {
    const size_t len = strlen(s);
    uint16_t *u = cm_alloc(c, (len + 2) * 2);              // (no form is shorter than what it stands for)
    uint32_t k = 0;
    for (const char *p = s; *p;) {
        const uint8_t ch = (uint8_t)*p;
        if (ch == '{' && p[1] == '{') { u[k++] = '{', p += 2; continue; }
        if (ch == '{') {
            p++;
            const bool raw = *p == '=';
            if (raw) p++;
            const uint32_t head = k;
            if (!raw) k += 2;
            for (;;) {
                const int v = hex4(&p);
                if (v < 0) break;
                u[k++] = (uint16_t)v;
                if (*p != ' ') break;
                p++;
            }
            if (*p != '}' || k == head + (raw ? 0 : 2)) { *why = "a { starts a code like {0114 0000}. Write {{ for the character itself"; return NULL; }
            p++;
            if (!raw) {
                if (k - head - 2 > 0xFFFF) { *why = "a code is too long"; return NULL; }
                u[head] = 0x10, u[head + 1] = (uint16_t)(k - head - 2);
            }
            continue;
        }
        uint32_t v = ch;
        int more = ch < 0x80 ? 0 : ch >= 0xC2 && ch < 0xE0 ? 1 : ch >= 0xE0 && ch < 0xF0 ? 2 : ch >= 0xF0 && ch < 0xF5 ? 3 : -1;
        if (more > 0) v = ch & (0x3F >> more);
        p++;
        for (; more > 0 && ((uint8_t)*p & 0xC0) == 0x80; more--) v = v << 6 | ((uint8_t)*p++ & 0x3F);
        if (more || v > 0x10FFFF || (v >= 0xD800 && v < 0xE000)) { *why = "it isn't UTF-8"; return NULL; }
        if (v == '\r' && *p == '\n') continue;             // (a changes file with Windows line ends)
        if (v >= 0x10000) u[k++] = (uint16_t)(0xD7C0 + (v >> 10)), u[k++] = (uint16_t)(0xDC00 | (v & 0x3FF));
        else u[k++] = (uint16_t)v;
    }
    u[k++] = 0;
    if (k > 0xFFFF) { *why = "it is too long"; return NULL; }
    *n = k;
    return u;
}

static void text_decode(Cm *c, CmBuf *o, const uint16_t *u, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v = u[i];
        if (v == 0x10 && i + 1 < n && u[i + 1] && u[i + 1] <= n - i - 2) {
            const uint32_t end = i + 2 + u[i + 1];
            for (uint32_t k = i + 2; k < end; k++) cm_put_str(c, o, cm_fmt(c, k == i + 2 ? "{%04X" : " %04X", u[k]));
            cm_put_str(c, o, "}");
            i = end - 1;
        } else if (v == '{') cm_put_str(c, o, "{{");
        else if ((v < 0x20 && v != '\n') || (v >= 0xDC00 && v < 0xE000) || (v >= 0xD800 && v < 0xDC00 && !(i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000)))
            cm_put_str(c, o, cm_fmt(c, "{=%04X}", v));
        else {
            if (v >= 0xD800 && v < 0xDC00) v = 0x10000 + ((v - 0xD800) << 10) + (u[++i] - 0xDC00u);
            uint8_t s[4];
            int k = 0;
            if (v < 0x80) s[k++] = (uint8_t)v;
            else if (v < 0x800) s[k++] = (uint8_t)(0xC0 | v >> 6);
            else if (v < 0x10000) s[k++] = (uint8_t)(0xE0 | v >> 12), s[k++] = (uint8_t)(0x80 | (v >> 6 & 63));
            else s[k++] = (uint8_t)(0xF0 | v >> 18), s[k++] = (uint8_t)(0x80 | (v >> 12 & 63)), s[k++] = (uint8_t)(0x80 | (v >> 6 & 63));
            if (v >= 0x80) s[k++] = (uint8_t)(0x80 | (v & 63));
            cm_put(c, o, s, (uint64_t)k);
        }
    }
}

// ---------------------------------------------------------------- the lines

typedef struct {
    Label label;                                            // p NULL: a file without labels
    CmCell text, flags;                                     // the text without its ending zeros
    const Row *row;                                         // the original's (NULL: a new line), used as it is while nobody changes it
} Msg;

static const uint16_t k_no_flags = 0;

static const char *msg_name(Cm *c, const Msg *m, int i) {
    return m->label.p ? cm_fmt(c, "%.*s", (int)m->label.n, m->label.p) : cm_fmt(c, "line %d", i + 1);
}

typedef struct { Msg *v; int n, cap; CmMap by_label; } Msgs;
static int msg_add(Cm *c, Msgs *l, const Label *label) {
    if (l->n >= 65535) return -1;
    if (l->n == l->cap) {
        Msg *grown = cm_alloc(c, sizeof(Msg) * (uint64_t)(l->cap = l->cap * 2 + 16));
        if (l->n) memcpy(grown, l->v, sizeof(Msg) * (size_t)l->n);
        l->v = grown;
    }
    l->v[l->n] = (Msg){.label = *label, .flags = {&k_no_flags, 2, NULL}};
    if (label->p && cm_map_get(&l->by_label, label->p, label->n, 0) < 0) cm_map_put(c, &l->by_label, label->p, label->n, 0, l->n);
    return l->n++;
}

static void set_text(Cm *c, Msgs *l, int at, const char *text, const char *by) {
    const char *why = "";
    uint32_t n;
    const uint16_t *u = text_encode(c, text, &n, &why);
    if (!u) cm_note(c, by, "the text of \"%s\" can't be used: %s.", msg_name(c, &l->v[at], at), why);
    else cm_set(c, &l->v[at].text, u, (n - 1) * 2ull, by, msg_name(c, &l->v[at], at));
}

static void changes_apply(Cm *c, Msgs *l, const CmInput *in, bool labels) {
    const MtToml *t = cm_changes(c, in, false);
    if (t && !labels) {
        cm_note(c, in->mod, "the labels (.tbl) are missing, so a changes file can't be used.");
        return;
    }
    for (int i = 0; t && i < t->n; i++) {
        const char *key = t->keys[i];
        const MtToml *v = t->items[i];
        if (v->type == MT_T_TABLE && !strcmp(key, "new")) {
            for (int k = 0; k < v->n; k++) {
                const char *label = v->keys[k];
                const uint32_t len = (uint32_t)strlen(label);
                if (v->items[k]->type != MT_T_STRING || !len || len > 200) {
                    cm_note(c, in->mod, "the new label \"%.200s\" needs a text in quotes. It is left out.", label);
                    continue;
                }
                int at = cm_map_get(&l->by_label, label, len, 0);
                if (at < 0) at = msg_add(c, l, &(Label){.p = label, .n = len});
                if (at >= 0) set_text(c, l, at, v->items[k]->s, in->mod);
            }
            continue;
        }
        const int at = cm_map_get(&l->by_label, key, (uint32_t)strlen(key), 0);
        if (v->type != MT_T_STRING) cm_note(c, in->mod, "\"%s\" needs a text in quotes. It is left out.", key);
        else if (at < 0) cm_note(c, in->mod, "there is no label \"%s\" (line %d of the changes file). It is left out. New labels go under [new].", key, v->line);
        else set_text(c, l, at, v->s, in->mod);
    }
}

void cm_message_merge(Cm *c, CmBlob *out) {
    Rows base;
    if (!rows_read(c, c->base, &base)) return;
    Labels names = {0};
    const bool labels = labels_of(c, CM_ORIGINAL, base.n, &names);
    Msgs l = {0};
    cm_map_init(c, &l.by_label, (uint32_t)base.n);
    for (int i = 0; i < base.n; i++) {
        const Row *r = &base.v[i];
        const int at = msg_add(c, &l, labels ? &names.v[i] : &(Label){0});
        l.v[at].text = (CmCell){r->u, r->text * 2ull, c->base_by};
        l.v[at].flags = (CmCell){&r->flags, 2, c->base_by};
        l.v[at].row = r;
    }
    for (int m = 0; m < c->n; m++) {
        const CmInput *in = &c->in[m];
        if (in->kind == CM_CHANGES) { changes_apply(c, &l, in, labels); continue; }
        Rows mine;
        Labels own = {0};
        if (!rows_read(c, in->data, &mine)) continue;
        const bool named = labels && labels_of(c, c->who[m], mine.n, &own);
        if (!named && mine.n != base.n)
            cm_note(c, in->mod, "the file has %d lines, the game's has %d, and there is no fitting .tbl beside it: the lines are taken by their number.",
                    mine.n, base.n);
        for (int i = 0; i < mine.n; i++) {
            const Row *r = &mine.v[i];
            int at = named ? cm_map_get(&l.by_label, own.v[i].p, own.v[i].n, 0) : i < base.n ? i : -1;
            if (at < 0 && named) at = msg_add(c, &l, &own.v[i]);
            if (at < 0) continue;
            const Row *o = l.v[at].row;
            if (!o || o->text != r->text || memcmp(o->u, r->u, r->text * 2ull))
                cm_set(c, &l.v[at].text, r->u, r->text * 2ull, in->mod, msg_name(c, &l.v[at], at));
            if (!o || o->flags != r->flags) cm_set(c, &l.v[at].flags, &r->flags, 2, in->mod, cm_fmt(c, "%s (flags)", msg_name(c, &l.v[at], at)));
        }
    }
    // the finished .tbl says which line is where; it has the game's labels and every mod's new ones
    Labels final = {0};
    int *order = NULL, n = base.n;
    if (labels && labels_of(c, CM_FINAL, -1, &final)) {
        order = cm_alloc(c, sizeof *order * (uint64_t)final.n);
        n = final.n - 1;
        for (int i = 0; i < n; i++) order[i] = cm_map_get(&l.by_label, final.v[i].p, final.v[i].n, 0);
        CmMap there;
        labels_map(c, &there, &final);
        for (int i = base.n; i < l.n; i++)
            if (cm_map_get(&there, l.v[i].label.p, l.v[i].label.n, 0) < 0) cm_note(c, l.v[i].text.by, "the new label \"%s\" is not in the labels file. It is left out.", msg_name(c, &l.v[i], i));
    } else {
        for (int i = base.n; i < l.n; i++) cm_note(c, l.v[i].text.by, "the new label \"%s\" can't be added.", msg_name(c, &l.v[i], i));
    }
    CmBuf o = {0};
    cm_put(c, &o, c->base.data, 16);
    const uint64_t head = 4 + 8ull * (uint64_t)n;
    cm_put(c, &o, NULL, head);
    cm_w16(o.p + 2, (uint16_t)n);
    for (int i = 0; i < n; i++) {
        const int at = order ? order[i] : i;
        const Msg *m = at < 0 ? NULL : &l.v[at];
        uint8_t *e;
        const uint64_t start = o.n - 16;
        uint32_t units = 1;
        const uint16_t *u = NULL;
        uint32_t text = 0;
        if (m && m->row && cm_same(&m->text, m->row->u, m->row->text * 2ull)) u = m->row->u, text = units = m->row->n;
        else if (m) u = m->text.p, text = (uint32_t)(m->text.n / 2), units = text < 0xFFFF ? text + 1 : text;
        cm_put(c, &o, NULL, units * 2ull);
        uint8_t *to = o.p + 16 + start;
        uint16_t key = line_key(i);
        for (uint32_t k = 0; k < units; k++, key = next_key(key)) cm_w16(to + 2 * k, (uint16_t)((k < text ? u[k] : 0) ^ key));
        cm_align(c, &o, 4);
        e = o.p + 16 + 4 + 8ull * (uint64_t)i;
        cm_w32(e, (uint32_t)start);
        cm_w16(e + 4, (uint16_t)units);
        cm_w16(e + 6, m ? *(const uint16_t *)m->flags.p : 0);
    }
    cm_w32(o.p + 4, (uint32_t)(o.n - 16));
    cm_w32(o.p + 16, (uint32_t)(o.n - 16));
    *out = (CmBlob){o.p, o.n};
}

// One mod's file alone is used as it is only if the finished labels are in the order it expects
bool cm_message_settled(Cm *c, int input) {
    CmBlob final, own;
    if (!cm_other(c, CM_FINAL, labels_path(c, c->path), &final)) return true;
    if (!cm_other(c, c->who[input], labels_path(c, c->path), &own) && !cm_other(c, CM_ORIGINAL, labels_path(c, c->path), &own)) return true;
    return own.size == final.size && !memcmp(own.data, final.data, (size_t)own.size);
}

void cm_message_show(Cm *c, CmBuf *out) {
    Rows r;
    Labels names;
    if (!rows_read(c, c->base, &r)) return;
    if (!labels_of(c, CM_ORIGINAL, r.n, &names)) { cm_put_str(c, out, "# The labels (.tbl) are missing.\n"); return; }
    for (int i = 0; i < r.n; i++) {
        CmBuf text = {0};
        text_decode(c, &text, r.v[i].u, r.v[i].text);
        cm_put_quoted(c, out, names.v[i].p, names.v[i].n);
        cm_put_str(c, out, " = ");
        cm_put_quoted(c, out, (const char *)text.p, text.n);
        cm_put_str(c, out, "\n");
    }
}

// ---------------------------------------------------------------- the labels

void cm_labels_merge(Cm *c, CmBlob *out) {
    Labels base;
    if (!labels_read(c, c->base, &base)) return;
    CmMap there;
    labels_map(c, &there, &base);
    CmBuf fresh = {0};
    uint32_t n = (uint32_t)base.n;
    for (int m = 0; m < c->n; m++) {
        const CmInput *in = &c->in[m];
        if (in->kind == CM_CHANGES) {                       // the .dat's changes file; what is wrong with it is said there
            const MtToml *t = cm_changes(c, in, true), *add = t ? mt_toml_get(t, "new") : NULL;
            for (int i = 0; add && add->type == MT_T_TABLE && i < add->n; i++) {
                const char *label = add->keys[i];
                const uint32_t len = (uint32_t)strlen(label);
                if (add->items[i]->type != MT_T_STRING || !len || len > 200 || n >= 65535 || cm_map_get(&there, label, len, 0) >= 0) continue;
                uint8_t head[10];
                cm_w64(head, cm_hash(label, len));
                cm_w16(head + 8, (uint16_t)(len + 1));
                cm_put(c, &fresh, head, 10);
                cm_put(c, &fresh, label, len + 1);
                cm_map_put(c, &there, label, len, 0, (int)n++);
            }
            continue;
        }
        Labels mine;
        if (!labels_read(c, in->data, &mine)) continue;
        for (int i = 0; i < mine.n - 1 && n < 65535; i++) {
            const Label *x = &mine.v[i];
            if (cm_map_get(&there, x->p, x->n, 0) >= 0) continue;
            cm_put(c, &fresh, x->raw, x->raw_n);
            cm_map_put(c, &there, x->p, x->n, 0, (int)n++);
        }
    }
    CmBuf o = {0};
    const Label *end = &base.v[base.n - 1];
    cm_put(c, &o, c->base.data, (uint64_t)(end->raw - c->base.data));
    cm_put(c, &o, fresh.p, fresh.n);
    cm_put(c, &o, end->raw, end->raw_n);
    cm_w32(o.p + 4, n);
    *out = (CmBlob){o.p, o.n};
}
