// The merge engine (modloader/src/cm_merge*.c), driven by tools/test_modloader_merge.py over stdin and stdout. Every value is a u32
// length and its bytes; length 0xFFFFFFFF: none. Inputs are copied to blocks of their exact size, so a sanitizer sees every read
// past an end.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "cm_merge.h"

int g_cm_force;                                             // write files anew even without a change (cm_merge.c)

typedef struct { char *mod; int kind; CmBlob b; } In;
typedef struct { int who; char *path; CmBlob b; } Other;
typedef struct { char *path; CmBlob original; In in[8]; int n; Other other[24]; int n_other; CmLoose loose[8]; int n_loose; bool unpack; } Job;

static uint8_t *g_out;
static size_t g_n, g_cap;
static bool g_quiet;
static void put(const void *p, size_t n) {
    if (g_quiet) return;
    if (g_n + n > g_cap) g_out = realloc(g_out, g_cap = (g_n + n) * 2);
    if (n) memcpy(g_out + g_n, p, n);
    g_n += n;
}
static void put_u32(uint32_t v) { put(&v, 4); }
static void put_blob(const void *p, uint64_t n) { put_u32(p ? (uint32_t)n : UINT32_MAX), put(p ? p : "", p ? (size_t)n : 0); }
static void put_text(const char *s) { put_blob(s, s ? strlen(s) : 0); }

static uint32_t get_u32(void) {
    uint32_t v;
    if (fread(&v, 4, 1, stdin) != 1) exit(0);
    return v;
}
static CmBlob get_blob(void) {
    const uint32_t n = get_u32();
    if (n == UINT32_MAX) return (CmBlob){0};
    uint8_t *p = malloc(n ? n : 1);
    if (n && fread(p, 1, n, stdin) != n) exit(3);
    return (CmBlob){p, n};
}
static char *get_text(void) {
    const CmBlob b = get_blob();
    char *s = malloc((size_t)b.size + 1);
    if (b.size) memcpy(s, b.data, (size_t)b.size);
    s[b.size] = 0;
    free((void *)b.data);
    return s;
}
static void get_job(Job *j) {
    memset(j, 0, sizeof *j);
    j->path = get_text();
    j->original = get_blob();
    j->n = (int)get_u32();
    for (int i = 0; i < j->n; i++) j->in[i].mod = get_text(), j->in[i].kind = (int)get_u32(), j->in[i].b = get_blob();
    j->n_other = (int)get_u32();
    for (int i = 0; i < j->n_other; i++) j->other[i].who = (int)get_u32(), j->other[i].path = get_text(), j->other[i].b = get_blob();
    j->n_loose = (int)get_u32();
    for (int i = 0; i < j->n_loose; i++) {
        const char *mod = get_text(), *path = get_text();
        j->loose[i] = (CmLoose){cm_path_hash(path), mod, (int)get_u32()};
        free((char *)path);
    }
    j->unpack = get_u32();
}
static void free_job(Job *j) {
    free(j->path), free((void *)j->original.data);
    for (int i = 0; i < j->n; i++) free(j->in[i].mod), free((void *)j->in[i].b.data);
    for (int i = 0; i < j->n_other; i++) free(j->other[i].path), free((void *)j->other[i].b.data);
    for (int i = 0; i < j->n_loose; i++) free((char *)j->loose[i].mod);
}

static uint8_t *g_messages;                                 // conflicts and notes, sent after the result
static size_t g_messages_n;
static void say(char kind, const char *a, const char *b, const char *c) {
    const char *v[3] = {a, b, c};
    if (g_quiet) return;
    for (int i = -1; i < 3; i++) {
        const uint32_t n = i < 0 ? 1 : (uint32_t)strlen(v[i]);
        g_messages = realloc(g_messages, g_messages_n + 4 + n);
        memcpy(g_messages + g_messages_n, &n, 4);
        memcpy(g_messages + g_messages_n + 4, i < 0 ? &kind : v[i], n);
        g_messages_n += 4 + n;
    }
}
static void on_conflict(void *user, const CmConflict *c) {
    if (strcmp(c->path, ((Job *)user)->path)) abort();
    say('C', c->what, c->winner, c->loser);
}
static void on_note(void *user, const char *mod, const char *text) { (void)user, say('N', mod, text, ""); }
static bool on_other(void *user, int who, const char *path, CmBlob *out) {
    const Job *j = user;
    for (int i = 0; i < j->n_other; i++)
        if (j->other[i].who == who && !strcmp(j->other[i].path, path)) { *out = j->other[i].b; return out->data != NULL; }
    return false;
}
// The tests' "Oodle": every byte XOR the first one
static bool on_unpack(void *user, int type, const void *in, size_t n, void *out, size_t size) {
    (void)user;
    if (type != 3 || n < size + 1) return false;
    for (size_t i = 0; i < size; i++) ((uint8_t *)out)[i] = ((const uint8_t *)in)[i + 1] ^ *(const uint8_t *)in;
    return true;
}
static CmHost host_of(Job *j) { return (CmHost){j, on_conflict, on_note, on_other, j->unpack ? on_unpack : NULL}; }

static bool on_read(void *user, int source, uint64_t at, void *buf, uint64_t n) {
    const Job *j = user;
    const CmBlob b = source ? j->in[source - 1].b : j->original;
    if (source < 0 || source > j->n || at > b.size || n > b.size - at) return false;
    memcpy(buf, b.data + at, (size_t)n);
    return true;
}

static uint32_t g_rand = 1;
static uint32_t rnd(uint32_t n) {
    g_rand ^= g_rand << 13, g_rand ^= g_rand >> 17, g_rand ^= g_rand << 5;
    return n ? g_rand % n : 0;
}
static void run_merge(Job *j) {
    CmInput in[8];
    for (int i = 0; i < j->n; i++) in[i] = (CmInput){j->in[i].mod, j->in[i].kind, j->in[i].b};
    const CmHost host = host_of(j);
    uint8_t *out;
    uint64_t n;
    const int r = cm_merge(j->path, j->original, in, j->n, &host, &out, &n);
    if ((r == CM_OK) != (out != NULL)) abort();
    put_u32((uint32_t)r);
    put_blob(out, n);
    free(out);
}
static void run_pack(Job *j) {
    CmPackInput in[8];
    for (int i = 0; i < j->n; i++) in[i] = (CmPackInput){j->in[i].mod, j->in[i].b.size};
    const CmHost host = host_of(j);
    CmPack *pack;
    const int r = cm_merge_pack(j->path, j->original.size, in, j->n, j->loose, j->n_loose, on_read, j, &host, &pack);
    if ((r == CM_OK) != (pack != NULL)) abort();
    put_u32((uint32_t)r);
    if (!pack) { put_blob(NULL, 0); return; }
    if (pack->size > 1u << 30) abort();
    uint64_t at = 0;
    for (int i = 0; i < pack->n_ranges; at += pack->ranges[i++].size)
        if (pack->ranges[i].at != at || !pack->ranges[i].size) abort();
    if (at != pack->size) abort();
    uint8_t *all = malloc(pack->size ? (size_t)pack->size : 1), *part = malloc(5000);
    if (!cm_pack_read(pack, on_read, j, 0, all, pack->size) || cm_pack_read(pack, on_read, j, pack->size, part, 1)) abort();
    for (int i = 0; i < 50 && pack->size; i++) {            // any part is the same as in the whole
        const uint64_t from = rnd((uint32_t)pack->size), left = pack->size - from, n = rnd(left < 5000 ? (uint32_t)left : 5000);
        if (!cm_pack_read(pack, on_read, j, from, part, n) || memcmp(part, all + from, (size_t)n)) abort();
    }
    put_blob(all, pack->size);
    put_u32((uint32_t)pack->n_ranges), put_u32((uint32_t)pack->replaced), put_u32((uint32_t)pack->added), put_u32((uint32_t)pack->hidden);
    free(all), free(part);
    cm_pack_free(pack);
}
static void run_show(Job *j) {
    const CmHost host = host_of(j);
    uint8_t *out;
    uint64_t n;
    put_u32((uint32_t)cm_show(j->path, j->original, &host, &out, &n));
    put_blob(out, n);
    free(out);
}
static void run(char what, Job *j) {
    if (what == 'M') run_merge(j);
    else if (what == 'P') run_pack(j);
    else run_show(j);
}

// One of the job's files damaged: some bytes, a number, or cut short
static void damage(CmBlob *b) {
    if (!b->data || !b->size) return;
    static const uint32_t k_odd[] = {0, 1, 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFF, 0x10000, 4, 0xFFFFFFF0};
    uint8_t *p = (uint8_t *)b->data;
    const uint32_t size = (uint32_t)b->size, near = rnd(2) && size > 200 ? 200 : size;   // (heads matter more)
    switch (rnd(4)) {
    case 0: for (uint32_t i = rnd(6) + 1; i; i--) p[rnd(near)] = (uint8_t)rnd(256); break;
    case 1: p[rnd(near)] ^= (uint8_t)(1u << rnd(8)); break;
    case 2: if (size >= 4) memcpy(p + rnd(near - 3) / 4 * 4, &k_odd[rnd(9)], 4); break;
    default: {
        const uint32_t n = rnd(size + 1);
        uint8_t *cut = malloc(n ? n : 1);
        memcpy(cut, p, n);
        free(p);
        *b = (CmBlob){cut, n};
    }
    }
}
static CmBlob copy(CmBlob b) {
    if (!b.data) return b;
    uint8_t *p = malloc(b.size ? (size_t)b.size : 1);
    memcpy(p, b.data, (size_t)b.size);
    return (CmBlob){p, b.size};
}
static void fuzz(char what, const Job *j, int rounds) {
    g_quiet = true;
    for (int i = 0; i < rounds; i++) {
        Job x = *j;
        x.original = copy(j->original);
        for (int k = 0; k < x.n; k++) x.in[k].b = copy(j->in[k].b);
        for (int k = 0; k < x.n_other; k++) x.other[k].b = copy(j->other[k].b);
        for (uint32_t k = rnd(3) + 1; k; k--) {
            const int at = (int)rnd((uint32_t)(1 + x.n + x.n_other));
            damage(!at ? &x.original : at <= x.n ? &x.in[at - 1].b : &x.other[at - 1 - x.n].b);
        }
        g_cm_force = (int)rnd(2);
        run(what, &x);
        free((void *)x.original.data);
        for (int k = 0; k < x.n; k++) free((void *)x.in[k].b.data);
        for (int k = 0; k < x.n_other; k++) free((void *)x.other[k].b.data);
    }
    g_quiet = false;
    g_cm_force = 0;
}

int main(void) {
#ifdef _WIN32
    _setmode(0, _O_BINARY), _setmode(1, _O_BINARY);
#endif
    for (;;) {
        const int what = getchar();
        if (what == EOF) break;
        g_n = 0, g_messages_n = 0;
        if (what == 'F') { g_cm_force = (int)get_u32(); continue; }
        if (what == 'Z') {
            const char kind = (char)getchar();
            const int rounds = (int)get_u32();
            g_rand = get_u32() | 1;
            Job j;
            get_job(&j);
            fuzz(kind, &j, rounds);
            free_job(&j);
        } else if (what == 'Q') {                           // the questions about a path
            char *path = get_text(), also[256] = "";
            const CmBlob b = get_blob();
            put_u32(cm_can_merge(path, b)), put_u32(cm_takes_changes(path));
            put_text(cm_changes_also(path, also, sizeof also) ? also : NULL);
            const uint64_t h = cm_path_hash(path);
            put_blob(&h, 8);
            free(path), free((void *)b.data);
        } else {
            Job j;
            get_job(&j);
            run((char)what, &j);
            free_job(&j);
        }
        put_blob(g_messages ? (void *)g_messages : "", g_messages_n);
        const uint32_t n = (uint32_t)g_n;
        fwrite(&n, 4, 1, stdout), fwrite(g_out, 1, g_n, stdout), fflush(stdout);
    }
    free(g_out), free(g_messages);
    return 0;
}
