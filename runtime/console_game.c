// Test inputs for the game's own calculations. Only reached on the guest thread.
// Both a live game and the lab use the tables loaded by the game itself.
#ifndef _WIN32
#define _GNU_SOURCE
#include <sys/uio.h>
#include <unistd.h>
#else
#include <windows.h>
#endif
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "console.h"
#include "hook.h"
#include "lab.h"

#define ADDR(off) (MAIN_BASE + (off))
static bool error(char *out, size_t cap, const char *why) {
    snprintf(out, cap, "%s", why);
    return false;
}
static bool number(const char *s, int min, int max, int *v) {
    char *end;
    long n = strtol(s, &end, 10);
    if (!*s || *end || n < min || n > max) return false;
    *v = (int)n;
    return true;
}

static bool read_at(uint64_t a, void *out, size_t size) {
    if (a < GUEST_LO || a >= GUEST_HI || size > GUEST_HI - a) return false;
#ifdef _WIN32
    SIZE_T n;
    return ReadProcessMemory(GetCurrentProcess(), (void *)a, out, size, &n) && n == size;
#else
    struct iovec dst = {out, size}, src = {(void *)a, size};
    return process_vm_readv(getpid(), &dst, 1, &src, 1, 0) == (ssize_t)size;
#endif
}
static uint64_t pointer(uint64_t a) {
    uint64_t p;
    return read_at(a, &p, sizeof p) ? p : 0;
}

static uint32_t invoke(Cpu *cpu, uint64_t off, uint64_t a, uint64_t b) {
    return (uint32_t)game_call(cpu, ADDR(off), (uint64_t[]){a, b}, 2);
}

static bool experience(ConsoleCall *c, char *out, size_t cap) {
    int a[6] = {0, 0, 0, 1, 0, 100};
    const int lo[] = {1, 1, 1, 0, 0, 1}, hi[] = {65535, 100, 100, 1, 255, 100};
    if (c->argc < 4 || c->argc > 7) return error(out, cap, "Use calc.exp BASE ENEMY_LEVEL OWN_LEVEL [FOUGHT FRIENDSHIP CAP]");
    for (int i = 0; i < c->argc - 1; i++)
        if (!number(c->argv[i+1], lo[i], hi[i], &a[i])) return error(out, cap, "Invalid experience input");
    struct {
        int limit, base, enemy, own, friendship;
        uint8_t fought, share, egg, boost, original, foreign;
    } in = {a[5], a[0], a[1], a[2], a[4], a[3], 1, 0, 0, 1, 0};
    struct { uint32_t exp; uint8_t shared, bonus; } result = {0};
    invoke(c->cpu, 0xf9c570, (uintptr_t)&result, (uintptr_t)&in);
    snprintf(out, cap, "{\"exp\":%u,\"shared\":%s,\"bonus\":%s}", result.exp,
             result.shared ? "true" : "false", result.bonus ? "true" : "false");
    return true;
}

extern int fs_romfs_list(void (*cb)(const char *, uint64_t, uint64_t, void *), void *);
extern long long fs_romfs_pread(void *, uint64_t, uint64_t);
typedef struct { const char *path; uint8_t *data; uint64_t size, off; } File;
static void locate(const char *path, uint64_t off, uint64_t size, void *user) {
    File *f = user;
    if (!strcmp(path + (*path == '/'), f->path)) { f->size = size; f->off = off; }
}
static bool load(File *f) {
    if (f->data) return true;
    fs_romfs_list(locate, f);
    if (f->size < 8 || f->size > (4 << 20)) return false;
    uint8_t *p = malloc(f->size);
    if (!p || fs_romfs_pread(p, f->size, f->off) != (long long)f->size) { free(p); return false; }
    f->data = p;
    return true;
}
static bool personal(Cpu *cpu, int id, int form, unsigned char fields[18]) {
    uint64_t addr = ADDR(0x42f23a0) + id * 32, row;
    uint64_t args[] = {id, form};
    uint64_t v[2], p = pointer(addr);
    if (!read_at(p, v, sizeof v) || v[1] < v[0] || v[1] - v[0] < 8u * (form + 1) ||
        !(row = pointer(v[0] + form * 8)) || row != game_call(cpu, ADDR(0x2b53064), args, 2)) return false;
    int32_t delta;
    uint16_t vt[20] = {0};
    if (!read_at(row, &delta, 4) || !read_at(row - delta, vt, sizeof vt)) return false;
    for (int i = 0; i <= 17; i++) {
        fields[i] = 0;
        if (vt[0] < 6 + i * 2 || !vt[2+i]) continue;
        if (!read_at(row + vt[2+i], &fields[i], 1)) return false;
    }
    return true;
}

static bool stats(ConsoleCall *c, char *out, size_t cap) {
    bool base = !strcmp(c->argv[0], "data.species");
    int id, lv = 1, effort = 0, nature = 0, form = 0;
    if (c->argc < (base ? 2 : 3) || c->argc > (base ? 3 : 6) || !number(c->argv[1], 1, 905, &id) ||
        (!base && (!number(c->argv[2], 1, 100, &lv) || (c->argc > 3 && !number(c->argv[3], 0, 10, &effort)) ||
                   (c->argc > 4 && !number(c->argv[4], 0, 24, &nature)))) ||
        (c->argc == (base ? 3 : 6) && !number(c->argv[c->argc-1], 0, 27, &form)))
        return error(out, cap, "Check species (1-905), form (0-27), level (1-100), effort (0-10) and nature (0-24)");
    unsigned char f[18];
    if (!personal(c->cpu, id, form, f)) return error(out, cap, "No species data for this form yet");
    if (base) {
        snprintf(out, cap, "{\"species\":%d,\"form\":%d,\"present\":%s,\"types\":[%u,%u],"
                 "\"hp\":%u,\"attack\":%u,\"defence\":%u,\"sp_attack\":%u,\"sp_defence\":%u,\"speed\":%u,\"catch_rate\":%u}",
                 id, form, f[2] ? "true" : "false", f[3], f[4], f[8], f[9], f[10], f[11], f[12], f[13], f[17]);
        return true;
    }
    if (!f[2]) return error(out, cap, "Species unavailable in this game");
    // Disposable, already-open accessor. Set every input through the game's setters.
    uint64_t param[24] = {0}, access[7] = {ADDR(0x418aeb0)}, core[45] = {0}, party[2] = {0};
    uint64_t a = (uintptr_t)access;
    param[0x98/8] = a;
    access[1] = (uintptr_t)party;
    access[2] = (uintptr_t)core;
    access[3] = 0x100;
    game_call(c->cpu, ADDR(0x32a4620), (uint64_t[]){a + 0x24, 0, 1}, 3);
    invoke(c->cpu, 0x2b79bc4, a, id);
    invoke(c->cpu, 0x2b7f4bc, a, form);
    invoke(c->cpu, 0x2b78264, a, lv);
    invoke(c->cpu, 0x2b7fb3c, a, nature);
    static const unsigned set[] = {0x2b87e8c, 0x2b881cc, 0x2b8850c, 0x2b88b8c, 0x2b88ecc, 0x2b8884c};
    static const unsigned calc[] = {0x2b5e31c, 0x2b5e59c, 0x2b5e850, 0x2b5eb08, 0x2b5edc0, 0x2b5f078};
    unsigned s[6];
    bool valid = invoke(c->cpu, 0x2b6849c, a, 0) == (unsigned)id &&
                 invoke(c->cpu, 0x2b68174, a, 0) == (unsigned)lv &&
                 invoke(c->cpu, 0x2b6f924, a, 0) == (unsigned)form;
    if (valid) for (int i = 0; i < 6; i++) {
        invoke(c->cpu, set[i], a, effort);
        s[i] = invoke(c->cpu, calc[i], (uintptr_t)param, 0);
    }
    invoke(c->cpu, 0x32a4610, a + 0x24, 0);
    if (!valid) return error(out, cap, "Could not prepare this form");
    snprintf(out, cap, "{\"species\":%d,\"level\":%d,\"hp\":%u,\"attack\":%u,\"defence\":%u,"
             "\"sp_attack\":%u,\"sp_defence\":%u,\"speed\":%u}", id, lv, s[0], s[1], s[2], s[3], s[4], s[5]);
    return true;
}

static bool config(void) {
    uint8_t guard;
    uint64_t g = pointer(ADDR(0x42a6fd0));
    return g && read_at(ADDR(0x42a6fe0), &guard, 1) && (guard & 1) && pointer(g + 0x60) && pointer(g + 0x58);
}

static bool damage(ConsoleCall *c, char *out, size_t cap) {
    int a[6] = {0};
    const int hi[] = {65535, 100, 65535, 65535, 1, 1};
    if (c->argc != 5 && c->argc != 7) return error(out, cap, "Use calc.damage POWER LEVEL ATTACK DEFENCE [ATK_RANK DEF_RANK]");
    for (int i = 0; i < c->argc - 1; i++)
        if (!number(c->argv[i+1], i < 4 ? 1 : -1, hi[i], &a[i])) return error(out, cap, "Invalid damage input");
    if (!config()) return error(out, cap, "Battle settings are unavailable");
    unsigned value = invoke(c->cpu, 0x83dde0, (uintptr_t)a, 0);
    snprintf(out, cap, "{\"damage\":%u}", value);
    return true;
}

static bool capture(ConsoleCall *c, char *out, size_t cap) {
    int a[] = {0, 0, 0, 0, 28, 0, 0};
    const int hi[] = {905, 100, 65535, 65535, 37, 10, 7};
    if (c->argc < 5 || c->argc > 8) return error(out, cap, "Use calc.catch SPECIES LEVEL HP MAX_HP [BALL RANK STATUS]");
    for (int i = 0; i < c->argc - 1; i++)
        if (!number(c->argv[i+1], i < 5 ? 1 : 0, hi[i], &a[i])) return error(out, cap, "Invalid catch input");
    if (a[2] > a[3]) return error(out, cap, "HP exceeds maximum HP");
    unsigned char f[18];
    if (!personal(c->cpu, a[0], 0, f) || !f[2]) return error(out, cap, "No data for that species");
    if (!config()) return error(out, cap, "Capture settings are unavailable");
    int input[32] = {a[5], a[0], 0, a[1], [10] = a[2], [11] = a[3], [12] = a[6], [14] = a[4]};
    ((uint8_t *)input)[0x46] = 1;
    struct { int copy[32], forced; float index, threshold, chance; int rolls, state, pad[8]; } result = {0};
    invoke(c->cpu, 0x1805800, (uintptr_t)&result, (uintptr_t)input);
    if (!isfinite(result.index) || !isfinite(result.threshold) || !isfinite(result.chance))
        return error(out, cap, "Invalid capture result");
    snprintf(out, cap, "{\"index\":%.8g,\"threshold\":%.8g,\"chance\":%.8g,\"override\":%d}",
             result.index, result.threshold, result.chance, result.forced);
    return true;
}

static bool item_info(Cpu *cpu, int id, unsigned *pocket, unsigned *limit) {
    if (!pointer(pointer(ADDR(0x42a6f30)) + 0x80)) return false;
    uint64_t item[2] = {0};
    invoke(cpu, 0x2b4fb44, (uintptr_t)item, id);
    if (!item[0] || item[1] != (unsigned)id) return false;
    *pocket = invoke(cpu, 0x2b4fc60, (uintptr_t)item, 14);
    *limit = invoke(cpu, 0x2b4fc60, (uintptr_t)item, 27);
    return true;
}

static bool item(ConsoleCall *c, char *out, size_t cap) {
    int id;
    unsigned pocket, limit;
    if (c->argc != 2 || !number(c->argv[1], 1, 1828, &id)) return error(out, cap, "Use data.item ID (1-1828)");
    if (!item_info(c->cpu, id, &pocket, &limit)) return error(out, cap, "Item unavailable");
    snprintf(out, cap, "{\"item\":%d,\"pocket\":%u,\"stack_limit\":%u}", id, pocket, limit);
    return true;
}

static bool resource(uint64_t slot, bool move) {
    uint64_t p = pointer(slot);
    uint8_t ready;
    return p && pointer(p + 0x250) && (!move || (read_at(p + 0x1e1, &ready, 1) && ready));
}

static bool move_data(ConsoleCall *c, char *out, size_t cap) {
    int id;
    if (c->argc != 2 || !number(c->argv[1], 1, 850, &id)) return error(out, cap, "Use data.move ID (1-850)");
    if (!resource(ADDR(0x418af30) + 48*id, true)) return error(out, cap, "Move unavailable");
    unsigned usable = invoke(c->cpu, 0x2b8dc00, id, 0), type = invoke(c->cpu, 0x2b8dc80, id, 0);
    unsigned kind = invoke(c->cpu, 0x283b5e4, 0, id), power = invoke(c->cpu, 0x283b7d8, 0, id);
    unsigned accuracy = invoke(c->cpu, 0x283b848, 0, id);
    uint32_t param[3] = {0, 0, id};
    unsigned pp = invoke(c->cpu, 0x2b8df68, (uintptr_t)param, 0);
    snprintf(out, cap, "{\"move\":%d,\"usable\":%s,\"type\":%u,\"class\":%u,\"power\":%u,\"accuracy\":%u,\"pp\":%u}",
             id, usable ? "true" : "false", type, kind, power, accuracy, pp);
    return true;
}

static void init_spec(uint64_t *spec, int id, int lv, int form) {
    uint64_t p = (uintptr_t)spec;
    ST32(p + 0x28, id);
    ST16(p + 0x2c, form);
    ST8(p + 0x30, lv);
    memset((void *)(p + 0x32), 0xff, 7);
    ST8(p + 0x39, 1);
    memset((void *)(p + 0x3a), 0xff, 12);
}

static bool make_pokemon(ConsoleCall *c, char *out, size_t cap) {
    int id, lv, seed = 1, form = 0;
    if (c->argc < 3 || c->argc > 5 || !number(c->argv[1], 1, 905, &id) || !number(c->argv[2], 1, 100, &lv) ||
        (c->argc > 3 && !number(c->argv[3], 0, 1000000000, &seed)) ||
        (c->argc > 4 && !number(c->argv[4], 0, 27, &form))) return error(out, cap, "Use pokemon.make SPECIES LEVEL [SEED FORM]");
    uint8_t f[18];
    if (!personal(c->cpu, id, form, f) || !f[2] || f[15] >= 6) return error(out, cap, "Form unavailable");
    if (!resource(ADDR(0x418ab10) + 48*f[15], false)) return error(out, cap, "No growth table");
    if (!pointer(ADDR(0x4307c08))) return error(out, cap, "Waiting for game settings");
    // Roll the game's creation spec, write a boxed record, read it back using
    // a fresh accessor. No party, box, save or persistent RNG is touched.
    uint64_t spec[14] = {seed, 1, UINT64_MAX, 0x3ffffffffull, UINT64_MAX}, rolled[14], core[45] = {0};
    uint64_t p = (uintptr_t)spec;
    init_spec(spec, id, lv, form);
    invoke(c->cpu, 0x2b8bac0, (uintptr_t)rolled, p);
    invoke(c->cpu, 0x2b8c664, (uintptr_t)core, (uintptr_t)rolled);
    uint64_t access[7] = {ADDR(0x418aeb0), 0, (uintptr_t)core, 1}, a = (uintptr_t)access;
    game_call(c->cpu, ADDR(0x32a4620), (uint64_t[]){a + 0x24, 0, 1}, 3);
    unsigned number = invoke(c->cpu, 0x2b6849c, a, 0), exp = invoke(c->cpu, 0x2b68e44, a, 0);
    unsigned nature = invoke(c->cpu, 0x2b6fc70, a, 0), pid = invoke(c->cpu, 0x2b70958, a, 0);
    unsigned ability = invoke(c->cpu, 0x2b69538, a, 0);
    const unsigned get[] = {0x2b6bbd4, 0x2b6bf10, 0x2b6c24c, 0x2b6c588, 0x2b6c8c4, 0x2b6cc00};
    unsigned iv[6];
    for (int i = 0; i < 6; i++) iv[i] = invoke(c->cpu, get[i], a, 0);
    invoke(c->cpu, 0x32a4610, a + 0x24, 0);
    if (number != (unsigned)id || pid != (uint32_t)rolled[3]) return error(out, cap, "Record did not match the creation request");
    snprintf(out, cap, "{\"species\":%u,\"level\":%d,\"form\":%d,\"exp\":%u,\"nature\":%u,\"ability\":%u,"
             "\"pid\":%u,\"ivs\":[%u,%u,%u,%u,%u,%u]}", number, lv, form, exp, nature, ability, pid,
             iv[0], iv[1], iv[2], iv[3], iv[4], iv[5]);
    return true;
}

// Stable ordinals for bulk checks, even when the container's file order changes.
static char scripts[2048][152];
static int nscripts;
static void index_script(const char *path, uint64_t off, uint64_t size, void *user) {
    (void)off; (void)size; (void)user;
    const char prefix[] = "bin/haxe/release/";
    if (*path == '/') path++;
    if (strncmp(path, prefix, sizeof prefix - 1) || nscripts >= 2048) return;
    path += sizeof prefix - 1;
    size_t n = strlen(path);
    if (n <= 5 || n - 5 >= sizeof scripts[0] || strcmp(path+n-5, ".blua") ||
        strspn(path, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-/") != n-5) return;
    memcpy(scripts[nscripts++], path, n-5);
}
static int by_name(const void *a, const void *b) { return strcmp(a, b); }
static void index_scripts(void) {
    if (nscripts) return;
    fs_romfs_list(index_script, NULL);
    qsort(scripts, nscripts, sizeof scripts[0], by_name);
}
static bool list_scripts(ConsoleCall *c, char *out, size_t cap) {
    index_scripts();
    int start = 1;
    if (c->argc > 2 || (c->argc == 2 && !number(c->argv[1], 1, nscripts, &start)))
        return error(out, cap, "Use script.list [first index]");
    size_t n = snprintf(out, cap, "{\"count\":%d,\"first\":%d,\"scripts\":[", nscripts, start);
    for (int i = start-1; i < nscripts && i < start+49; i++)
        n += snprintf(out+n, cap-n, "%s\"%s\"", i == start-1 ? "" : ",", scripts[i]);
    strcpy(out+n, "]}");
    return true;
}

// The game registers some bindings once. Reuse a VM until lab.reset
// discards those registrations. Compiling a file never runs it.
// Only the isolated lab may execute arbitrary snippets (lab_protect catches
// guest faults and the watchdog limits loops, including calls into bindings).
static bool script(ConsoleCall *c, char *out, size_t cap) {
    bool run = !strcmp(c->argv[0], "lua");
    static uint8_t *pool;
    static unsigned generation;
    static uint64_t alloc[10], vm[12], L;
    static bool bound;
    enum { POOL_SIZE = 16 << 20 };
    const char *source = console_spaces(console_spaces(c->line) + strlen(c->argv[0]));
    size_t len = strlen(source);
    char path[256] = {0};
    File f = {.path = path};
    if (!run) {
        if (c->argc != 2 || len > 150 || strspn(source, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-/") != len)
            return error(out, cap, "Use script.check event/NAME or field/NAME or battle/NAME");
        int index;
        index_scripts();
        if (number(source, 1, nscripts, &index)) source = scripts[index-1];
        snprintf(path, sizeof path, "bin/haxe/release/%s%s.blua", strchr(source, '/') ? "" : "event/", source);
        if (!load(&f)) return error(out, cap, "Script file not found");
        source = (const char *)f.data;
        len = f.size;
    } else if (!len) return error(out, cap, "Use lua return EXPRESSION");
    if (!pool) pool = malloc(POOL_SIZE);
    if (!pool) { free(f.data); return error(out, cap, "Cannot allocate script memory"); }
    Cpu *cpu = c->cpu;
    uint64_t save[2], a = (uintptr_t)alloc, v = (uintptr_t)vm;
    if (!L || generation != lab_generation()) {
        memset(alloc, 0, sizeof alloc);
        memset(vm, 0, sizeof vm);
        bound = false;
        generation = lab_generation();
        game_call(cpu, ADDR(0x2ac5450), (uint64_t[]){a, (uintptr_t)pool, POOL_SIZE}, 3);
        game_call(cpu, ADDR(0x2acde80), (uint64_t[]){(uintptr_t)save, a, 0}, 3);
        game_call(cpu, ADDR(0x2ac36c4), (uint64_t[]){v, a, a}, 3);
        L = LD64(vm[2] + 8);
    } else game_call(cpu, ADDR(0x2acde80), (uint64_t[]){(uintptr_t)save, a, 0}, 3);
    if (run && !bound) {
        invoke(cpu, 0x1eb0138, vm[2], 0);
        static const struct { const char *name; unsigned addr; } libs[] = {
            {"_G", 0x56150}, {"math", 0x60630}, {"string", 0x6dac0}, {"table", 0x72970}, {"utf8", 0x74940}
        };
        for (unsigned i = 0; i < sizeof libs / sizeof *libs; i++) {
            game_call(cpu, ADDR(0x55bc0), (uint64_t[]){L, (uintptr_t)libs[i].name, ADDR(libs[i].addr), 1}, 4);
            invoke(cpu, 0x4ff10, L, -2);
        }
        bound = true;
    }
    int top = invoke(cpu, 0x4fef0, L, 0);
    int rc = game_call(cpu, ADDR(0x555e0), (uint64_t[]){L, (uintptr_t)source, len,
                       (uintptr_t)"=console", run ? (uintptr_t)"t" : 0}, 5);
    free(f.data);
    if (!rc && run) rc = game_call(cpu, ADDR(0x52e10), (uint64_t[]){L, 0, 1, 0, 0, 0}, 6);
    bool ok = rc == 0;
    if (!run && ok) snprintf(out, cap, "{\"script\":\"%s\",\"bytes\":%zu,\"loaded\":true}", c->argv[1], len);
    else {
        int type = invoke(cpu, 0x50310, L, -1);
        if (ok && type == 0) strcpy(out, "null");
        else if (ok && type == 1) strcpy(out, invoke(cpu, 0x50cc0, L, -1) ? "true" : "false");
        else {
            size_t n = 0;
            const char *s = (const char *)game_call(cpu, ADDR(0x50da0), (uint64_t[]){L, -1, (uintptr_t)&n}, 3);
            if (!s || n > 5000 || memchr(s, 0, n)) ok = error(out, cap, "Return one short text, number or boolean");
            else if (rc) ok = error(out, cap, s);
            else if (type == 3 && isfinite(strtod(s, NULL))) snprintf(out, cap, "%s", s);
            else ok = console_quote(out, cap, s);
        }
    }
    invoke(cpu, 0x4ff10, L, top);
    game_call(cpu, ADDR(0x530e0), (uint64_t[]){L, 5, 20}, 3);
    invoke(cpu, 0x2acdf00, (uintptr_t)save, 0);
    return ok;
}

static bool evolution(ConsoleCall *c, char *out, size_t cap) {
    int id, form = 0;
    if (c->argc < 2 || c->argc > 3 || !number(c->argv[1], 1, 905, &id) ||
        (c->argc == 3 && !number(c->argv[2], 0, 27, &form))) return error(out, cap, "Use evolution.check SPECIES [FORM]");
    uint64_t slots[2], p = pointer(ADDR(0x42f9500) + id * 32);
    if (!read_at(p, slots, sizeof slots) || slots[1] < slots[0] || slots[1] - slots[0] < 8u * (form+1) ||
        !pointer(slots[0] + form * 8)) return error(out, cap, "No evolution data for this form");
    uint32_t param[4] = {0, 0, id, form};
    size_t n = snprintf(out, cap, "{\"species\":%d,\"form\":%d,\"evolutions\":[", id, form);
    for (int i = 0; i < 255; i++) {
        unsigned method = invoke(c->cpu, 0x2b551b0, (uintptr_t)param, i);
        if (!method) break;
        unsigned arg = invoke(c->cpu, 0x2b55304, (uintptr_t)param, i);
        unsigned target = invoke(c->cpu, 0x2b55458, (uintptr_t)param, i);
        unsigned next = invoke(c->cpu, 0x2b555ac, (uintptr_t)param, i);
        unsigned lv = invoke(c->cpu, 0x2b55700, (uintptr_t)param, i);
        n += snprintf(out+n, cap-n, "%s{\"method\":%u,\"argument\":%u,\"target\":%u,\"form\":%u,\"level\":%u}",
                      i ? "," : "", method, arg, target, next, lv);
        if (n + 3 >= cap) return error(out, cap, "Too many evolutions");
    }
    strcpy(out+n, "]}");
    return true;
}

static bool text_get(ConsoleCall *c, char *out, size_t cap) {
    static const char *banks[] = {"item", "move", "type", "ability", "nature", "species"};
    int id, bank = 0;
    if (c->argc != 3 || !number(c->argv[2], 0, 65535, &id)) return error(out, cap, "Use text.get BANK ID");
    while (bank < 6 && strcmp(c->argv[1], banks[bank])) bank++;
    if (bank == 6) return error(out, cap, "Choose item, move, type, ability, nature or species");
    uint64_t sys = pointer(ADDR(0x42ab548)), data = pointer(sys + 0xb8 + bank * 0xa0);
    if (bank == 5) {
        uint8_t lang;
        if (id > 905 || !read_at(pointer(ADDR(0x4307c08)) + 0x258, &lang, 1) || lang < 1 || lang > 10)
            return error(out, cap, "Species names unavailable");
        data = pointer(pointer(ADDR(0x42f2380)) + 8*(lang + 1));
    }
    uint16_t count;
    if (!read_at(pointer(data + 0x90) + 2, &count, 2) || id >= count)
        return error(out, cap, "Name bank unavailable or index out of range");
    uint64_t buf[16] = {0};
    uint16_t units[1024] = {0};
    buf[0x58/8] = (uintptr_t)units;
    ST16((uintptr_t)buf + 0x78, 1024);
    ST8((uintptr_t)buf + 0x7c, 1);
    if (bank == 5) invoke(c->cpu, 0x2b52100, (uintptr_t)buf, id);
    else game_call(c->cpu, ADDR(0x2b2e33c), (uint64_t[]){data, id, (uintptr_t)buf}, 3);
    size_t n = 0;
    char encoded[6145];
    for (; n < 1024 && units[n]; n++) {
        if (units[n] == 0x10 || units[n] == 0xffff) break;
        snprintf(encoded + 6*n, 7, "\\u%04x", units[n]);
    }
    if (!n) return error(out, cap, "Empty name");
    snprintf(out, cap, "{\"bank\":\"%s\",\"id\":%d,\"loaded\":true,\"length\":%zu,\"text\":\"%s\"}",
             banks[bank], id, n, encoded);
    return true;
}

// These two catalogues are FlatBuffer vectors. Read only bounded scalar
// fields, then ask the game's item reader to resolve each entry. Availability
// in a shop or a drop roll depends on a save and isn't inferred here.
static uint32_t word(File *f, uint64_t off) {
    uint32_t value = 0;
    if (off <= f->size - 4) memcpy(&value, f->data + off, 4);
    return value;
}
static size_t field(File *f, size_t row, int index) {
    if (!row || row > f->size - 4) return 0;
    size_t vt = row - (int32_t)word(f, row);
    if (vt > f->size - 4 || (uint16_t)word(f, vt) < 6 + 2 * index) return 0;
    uint16_t off = word(f, vt + 4 + 2 * index);
    return off && row + off <= f->size - 4 ? row + off : 0;
}
static bool catalogue(ConsoleCall *c, char *out, size_t cap) {
    static File files[] = {{.path = "bin/appli/shop/bin/ha_shop_data.bin"}, {.path = "bin/pokemon/data/poke_drop_item.bin"}};
    bool drop = !strcmp(c->argv[0], "data.drop");
    File *f = &files[drop];
    int index;
    if (c->argc != 2 || !number(c->argv[1], 1, 65535, &index)) return error(out, cap, "Give a row number starting at 1");
    if (!load(f)) return error(out, cap, "Cannot load catalogue");
    uint64_t obj[12] = {0};
    invoke(c->cpu, 0x139de84, (uintptr_t)obj, (uintptr_t)f->data);
    size_t pos = field(f, obj[11] - (uintptr_t)f->data, 0);
    size_t vec = pos + word(f, pos);
    if (!pos || vec > f->size - 4 || word(f, vec) < (unsigned)index) return error(out, cap, "No such row");
    size_t slot = vec + 4 * index, row = slot + word(f, slot);
    if (!word(f, slot) || row > f->size - 4) return error(out, cap, "Bad catalogue offset");
    size_t n = snprintf(out, cap, "{\"row\":%d,\"rows\":%u,\"items\":[", index, word(f, vec));
    unsigned count = 0;
    for (int i = drop ? 1 : 2; i <= (drop ? 3 : 2); i += 2) {
        size_t at = field(f, row, i);
        unsigned id = at ? word(f, at) : 0, pocket, limit;
        if (!id) continue;
        if (id > 1828 || !item_info(c->cpu, id, &pocket, &limit)) return error(out, cap, "Invalid item in catalogue");
        n += snprintf(out+n, cap-n, "%s{\"item\":%u,\"pocket\":%u,\"stack_limit\":%u", count++ ? "," : "", id, pocket, limit);
        size_t rate = field(f, row, i+1);
        if (drop) n += snprintf(out+n, cap-n, ",\"weight\":%u", rate ? word(f, rate) : 0);
        out[n++] = '}';
    }
    snprintf(out+n, cap-n, "],\"count\":%u}", count);
    return true;
}

// Match the field process through its runtime type, then ask the game whether
// the current area has finished loading. Never keep object pointers across ticks.
static uint64_t changing_from;
static bool travelled;

static uint64_t field_player(Cpu *cpu) {
    uint64_t gm = pointer(ADDR(0x42a7000)), pm = pointer(gm + 0xc0);
    uint64_t procs = pointer(pm + 0xc0), count = pointer(pm + 0xc8);
    // Reject stacked processes (for example a battle or a menu on top).
    if (count != 1 || !pointer(pointer(pm + 0x58) + 0x18)) return 0;
    uint64_t field = pointer(procs);
    if (pointer(field) != ADDR(0x4155a10) || pointer(pointer(field + 0x58) + 0x10) != ADDR(0x42b13f0) ||
        !invoke(cpu, 0x217eddc, field, 0) || !invoke(cpu, 0x1d560b4, field, 0) ||
        !pointer(field + 0xd0) || !invoke(cpu, 0x1d5b238, field, 0)) return 0;
    // The request queues work. Refuse other field commands in this same
    // batch and until a different current area has finished initializing.
    if (changing_from && changing_from == pointer(pointer(field + 0xd0) + 0x1c8)) return 0;
    changing_from = 0;
    uint64_t player = game_call(cpu, ADDR(0xd90bd0), NULL, 0);
    uint64_t handle = pointer(player + 0x1a8), obj = pointer(handle + 0x18) - 0x50;
    uint32_t refs;
    if (pointer(player) != ADDR(0x413d710) || !read_at(handle + 12, &refs, 4) || !refs ||
        pointer(obj + 0x58) != handle || !pointer(pointer(obj) + 0x40)) return 0;
    return player;
}

static uint64_t current_field(void) {
    uint64_t pm = pointer(pointer(ADDR(0x42a7000)) + 0xc0);
    return pointer(pointer(pm + 0xc0));
}

static uint64_t area_modules(Cpu *cpu) {
    uint64_t ref[2] = {0};
    uint64_t data = pointer(current_field() + 0xd0);
    if (!data) return 0;
    invoke(cpu, 0x18d08dc, (uintptr_t)ref, data + 0x1c0);
    if (!ref[0]) return 0;
    uint64_t area = pointer(ref[0] + 0x18) - 0x50;
    bool ok = pointer(area + 0x58) == ref[0] && pointer(ref[0] + 0x10) == ADDR(0x42b1400);
    invoke(cpu, 0x2943934, ref[0], 0);
    return ok ? pointer(area + 0x70) : 0;
}

static bool name_at(uint64_t addr, char name[64]) {
    if (!read_at(addr, name, 64) || !*name || !memchr(name, 0, 64)) return false;
    return strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") == strlen(name);
}

bool console_in_field(Cpu *cpu, char *json, size_t cap) {
    uint64_t player = field_player(cpu);
    if (!player) return false;
    uint64_t area = area_modules(cpu), setting = pointer(area + 0xa8);
    char name[64];
    if (setting && pointer(setting + 0x58)) setting = game_call(cpu, ADDR(0x1f582dc), &area, 1);
    if (setting && pointer(setting + 0x68) && name_at(game_call(cpu, ADDR(0x1eb2a7c), &setting, 1), name))
        console_quote(json, cap, name);
    return true;
}

static bool travel(ConsoleCall *c, char *out, size_t cap) {
    bool go = !strcmp(c->argv[0], "area.go");
    int id = 0;
    if (go && travelled) return error(out, cap, "Only one area change per launch. Restart before travelling again");
    if (c->argc != (go ? 2 : 1) || (go && !number(c->argv[1], 0, 511, &id)))
        return error(out, cap, "Use area.list or area.go INDEX");
    uint64_t db = pointer(pointer(pointer(ADDR(0x42aa0c0)) + 0x78) + 0x70);
    if (!field_player(c->cpu) || !pointer(db + 0x278)) return error(out, cap, "Wait for the field to load");
    unsigned count = invoke(c->cpu, 0x17b46a4, 0, 0);
    if (!count || count > 512 || id >= (int)count) return error(out, cap, "Area unavailable");
    size_t n = 1;
    out[0] = '[';
    for (uint64_t i = id; i < count; i++) {
        char name[64];
        if (!name_at(game_call(c->cpu, ADDR(0x17b45fc), &i, 1), name)) return error(out, cap, "Cannot read this area");
        if (strlen(name) != 9 || strncmp(name, "ha_area0", 8) || name[8] < '0' || name[8] > '6') {
            if (go) return error(out, cap, "Choose an outdoor area from area.list");
            continue;
        }
        if (go) {
            char current[128] = "null";
            if (!console_in_field(c->cpu, current, sizeof current) || !strcmp(current, "null"))
                return error(out, cap, "Wait for a loaded area");
            char quoted[128];
            if (!console_quote(quoted, sizeof quoted, name) || !strcmp(current, quoted))
                return error(out, cap, "Already in that area");
            uint64_t field = current_field();
            changing_from = pointer(pointer(field + 0xd0) + 0x1c8);
            if (!changing_from) return error(out, cap, "No current area");
            travelled = true;
            invoke(c->cpu, 0x1d5a958, field, id);
            snprintf(out, cap, "{\"requested\":\"%s\"}", name);
            return true;
        }
        if (n+100 >= cap) return error(out, cap, "Too many areas");
        n += snprintf(out+n, cap-n, "%s{\"index\":%u,\"area\":\"%s\"}", n == 1 ? "" : ",", (unsigned)i, name);
    }
    strcpy(out+n, "]");
    return true;
}

static bool field_time(ConsoleCall *c, char *out, size_t cap) {
    bool set = !strcmp(c->argv[0], "time.set");
    int h = 0, m = 0, s = 0;
    if (c->argc != (set ? 3 : 1) || (set && (!number(c->argv[1], 0, 23, &h) || !number(c->argv[2], 0, 59, &m))))
        return error(out, cap, "Use time.get or time.set HOUR MINUTE");
    uint64_t clock = pointer(pointer(current_field() + 0xd0) + 0x1d0);
    if (!field_player(c->cpu) || !pointer(clock + 0xb8)) return error(out, cap, "Wait for the field clock");
    if (set) game_call(c->cpu, ADDR(0x24accdc), (uint64_t[]){clock, h, m, 0, 0}, 5);
    game_call(c->cpu, ADDR(0x24acc5c), (uint64_t[]){clock, (uintptr_t)&h, (uintptr_t)&m, (uintptr_t)&s}, 4);
    if ((unsigned)h > 23 || (unsigned)m > 59 || (unsigned)s > 59) return error(out, cap, "Invalid field time");
    snprintf(out, cap, "{\"hour\":%d,\"minute\":%d,\"second\":%d}", h, m, s);
    return true;
}

static bool weather(ConsoleCall *c, char *out, size_t cap) {
    bool set = !strcmp(c->argv[0], "weather.set");
    int id = 0;
    if (c->argc != (set ? 2 : 1) || (set && !number(c->argv[1], 0, 8, &id)))
        return error(out, cap, "Use weather.get or weather.set ID (0-8)");
    if (!field_player(c->cpu)) return error(out, cap, "Wait for the field");
    uint64_t w = pointer(area_modules(c->cpu) + 0xf0);
    uint32_t ids[4];
    if (!read_at(w + 0xb4, ids, sizeof ids)) return error(out, cap, "Weather unavailable");
    for (int i = 0; i < 4; i++) if (ids[i] > 8) return error(out, cap, "Invalid weather");
    if (set) {
        if (ids[2] || ids[3]) return error(out, cap, "Weather is locked by the game");
        invoke(c->cpu, 0x2499534, w, id);
        if (!read_at(w + 0xb8, &ids[1], 4) || ids[1] != (unsigned)id) return error(out, cap, "Weather change refused");
    }
    snprintf(out, cap, "{\"weather\":%u,\"override\":%u}", invoke(c->cpu, 0x24993f4, w, 0), ids[1]);
    return true;
}

static bool vector(Cpu *cpu, uint64_t off, uint64_t self, float v[4]) {
    GameRegs r;
    game_regs_save(cpu, &r);
    cpu->x[0] = self;
    guest_call(cpu, ADDR(off));
    memcpy(v, &cpu->v[0], 16);
    game_regs_restore(cpu, &r);
    return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]);
}

// The field can recycle these objects. Keep weak addresses only and check
// the component, its owner and its record afresh at each query.
static _Atomic uint64_t observed[256];
static atomic_uint characters;
static GuestFn character_original, create_original;

static void on_character(Cpu *cpu) {
    uint64_t self = cpu->x[0];
    character_original(cpu);
    observed[atomic_fetch_add(&characters, 1) % 256] = self;
}
static void on_create(Cpu *cpu) {
    uint64_t self = cpu->x[0];
    create_original(cpu);
    observed[atomic_fetch_add(&characters, 1) % 256] = self;
}

static bool nearby(ConsoleCall *c, char *out, size_t cap) {
    if (c->argc != 1) return error(out, cap, "Use pokemon.near without arguments");
    if (!field_player(c->cpu)) return error(out, cap, "Wait for a loaded field");
    size_t n = 1;
    out[0] = '[';
    uint64_t seen[256];
    unsigned count = 0;
    for (unsigned i = 0; i < 256; i++) {
        uint64_t self = observed[i];
        if (!self || pointer(self) != ADDR(0x4142ba8)) continue;
        unsigned j = 0;
        while (j < count && seen[j] != self) j++;
        if (j != count) continue;
        seen[count++] = self;
        uint64_t param = pointer(self + 0x5e8), owner = pointer(self + 0x1a8);
        uint64_t a = pointer(param + 0x98), obj = pointer(owner + 0x18) - 0x50;
        uint32_t refs;
        uint8_t core[360], party[16];
        if (pointer(param) != ADDR(0x418ae40) || pointer(a) != ADDR(0x418aeb0) ||
            !read_at(owner + 12, &refs, sizeof refs) || !refs || pointer(obj + 0x58) != owner ||
            !pointer(pointer(obj) + 0x40) || !read_at(pointer(a + 16), core, sizeof core) ||
            (pointer(a + 8) && !read_at(pointer(a + 8), party, sizeof party))) continue;
        float xyz[4];
        if (!vector(c->cpu, 0x1987f20, self, xyz)) continue;
        unsigned species = invoke(c->cpu, 0x2b6849c, a, 0), level = invoke(c->cpu, 0x2b68174, a, 0);
        if (!species || species > 905 || !level || level > 100) continue;
        if (n + 140 >= cap) return error(out, cap, "Too many loaded Pokémon");
        n += snprintf(out + n, cap - n, "%s{\"species\":%u,\"level\":%u,\"x\":%.8g,\"y\":%.8g,\"z\":%.8g}",
                      n == 1 ? "" : ",", species, level, xyz[0], xyz[1], xyz[2]);
    }
    strcpy(out + n, "]");
    return true;
}

static bool position(ConsoleCall *c, char *out, size_t cap) {
    bool warp = !strcmp(c->argv[0], "player.warp");
    if (c->argc != (warp ? 4 : 1)) return error(out, cap, "Use player.pos or player.warp X Y Z");
    float pos[4], dest[4] = {0}, rotation[4];
    if (warp) for (int i = 0; i < 3; i++) {
        char *end;
        dest[i] = strtof(c->argv[i+1], &end);
        if (*end || !isfinite(dest[i]) || fabsf(dest[i]) > 10000)
            return error(out, cap, "Give three finite coordinates in this area");
    }
    uint64_t player = field_player(c->cpu);
    uint64_t controller = player ? game_call(c->cpu, ADDR(0x20f4e20), &player, 1) : 0;
    if (pointer(controller) != ADDR(0x413db58) || pointer(controller + 0x1a8) != pointer(player + 0x1a8) ||
        !vector(c->cpu, 0x1987f20, controller, pos)) return error(out, cap, "Wait for the field to load");
    if (warp) {
        for (int i = 0; i < 3; i++)
            if (fabsf(dest[i] - pos[i]) > 100) return error(out, cap, "Stay within 100 units of the current position");
        if (invoke(c->cpu, 0x19eda38, player, 0) || !vector(c->cpu, 0x19f4e30, player, rotation) || !isfinite(rotation[3]))
            return error(out, cap, "Dismount first");
        game_call(c->cpu, ADDR(0x1983770), (uint64_t[]){controller, (uintptr_t)dest, (uintptr_t)rotation}, 3);
        if (!vector(c->cpu, 0x19f4c4c, player, pos)) return error(out, cap, "Could not read the new position");
        for (int i = 0; i < 3; i++)
            if (fabsf(dest[i] - pos[i]) > .1f) return error(out, cap, "Warp did not reach the destination");
    }
    snprintf(out, cap, "{\"x\":%.8g,\"y\":%.8g,\"z\":%.8g}", pos[0], pos[1], pos[2]);
    return true;
}

// Resolve only names present in the live save's maps. A missing key and
// an existing key whose value is zero look the same through the game getter.
static uint64_t entry(uint64_t map, uint64_t key) {
    uint64_t buckets = pointer(map), count = pointer(map+8);
    if (!buckets || !count || count > 65536) return 0;
    uint64_t p = pointer(buckets + 8*(key%count));
    for (int i = 0; p && i < 256; i++) {
        p = pointer(p);
        if (!p || pointer(p+8)%count != key%count) break;
        if (pointer(p+0x10) == key) return p+0x18;
    }
    return 0;
}

static bool event_value(ConsoleCall *c, char *out, size_t cap) {
    bool flag = c->argv[0][0] == 'f', set = c->argv[0][5] == 's';
    int value = 0;
    if (c->argc != (set ? 3 : 2) || strlen(c->argv[1]) > 128 ||
        (set && !number(c->argv[2], 0, flag ? 1 : 65535, &value)))
        return error(out, cap, "Give a name. For set, add 0 or 1 for a flag, 0 to 65535 for a work");
    uint64_t key = 0xcbf29ce484222645ULL;
    for (const unsigned char *p = (const unsigned char *)c->argv[1]; *p; p++) key = (key ^ *p) * 1099511628211ULL;
    uint64_t block = pointer(pointer(ADDR(0x42a6ee0)) + 0x228);
    if (!field_player(c->cpu) || pointer(block) != ADDR(0x40f1150)) return error(out, cap, "Wait for a loaded field");
    uint64_t p = entry(pointer(block + (flag ? 0x1b8 : 0x1d8)), key);
    if (!p) return error(out, cap, "Name not found in this save");
    if (set) {
        unsigned fn = flag ? (value ? 0xff4de4 : 0xff4ffc) : 0xff4ab0;
        game_call(c->cpu, ADDR(fn), (uint64_t[]){block, (uintptr_t)&key, value}, 3);
    }
    unsigned got = invoke(c->cpu, flag ? 0xff4bb4 : 0xff5878, block, (uintptr_t)&key), check = 0;
    if (!read_at(p, &check, flag ? 1 : 4) || got != check || (set && check != (unsigned)value))
        return error(out, cap, "Cannot verify this value");
    snprintf(out, cap, "{\"value\":%d}", (int)got);
    return true;
}

static bool dex(ConsoleCall *c, char *out, size_t cap) {
    int id;
    if (c->argc != 2 || !number(c->argv[1], 1, 905, &id)) return error(out, cap, "Use dex.get SPECIES");
    uint64_t d = pointer(pointer(ADDR(0x42a6ee0)) + 0x298);
    uint16_t check;
    if (!field_player(c->cpu) || pointer(d) != ADDR(0x40f23c8) || !read_at(d+0xe6+id*0x58, &check, 2))
        return error(out, cap, "No research data available");
    unsigned caught = invoke(c->cpu, 0x102ec0c, d, id);
    if (caught != check) return error(out, cap, "Cannot verify research data");
    snprintf(out, cap, "{\"species\":%d,\"caught\":%u,\"research\":%u}", id, caught, invoke(c->cpu, 0x102ecd0, d, id));
    return true;
}

static bool team(ConsoleCall *c, char *out, size_t cap) {
    bool box = !strcmp(c->argv[0], "box.list"), add = !strcmp(c->argv[0], "party.add");
    int page = 0, id, lv;
    if (c->argc != (box ? 2 : add ? 3 : 1) || (box && !number(c->argv[1], 1, 32, &page)) ||
        (add && (!number(c->argv[1], 1, 905, &id) || !number(c->argv[2], 1, 100, &lv))))
        return error(out, cap, "Use party.list, party.add SPECIES LEVEL or box.list NUMBER (1-32)");
    Cpu *cpu = c->cpu;
    uint64_t party = pointer(pointer(pointer(ADDR(0x42a7000)) + 0xd0) + 0x58);
    uint64_t heap = pointer(pointer(ADDR(0x42ab518)) + 0x388);
    uint64_t storage = pointer(pointer(ADDR(0x42a6ee0)) + 0x240);
    if (!field_player(cpu) || !pointer(heap) || pointer(storage) != ADDR(0x40f0ac0) ||
        pointer(party) != ADDR(0x418ad18)) return error(out, cap, "Wait for a loaded party in the field");
    unsigned count = box ? 30 : invoke(cpu, 0x2b58424, party, 0);
    if (!box && count > 6) return error(out, cap, "Invalid party size");
    if (add) {
        if (count >= 6) return error(out, cap, "Party is full");
        uint8_t f[18];
        if (!personal(cpu, id, 0, f) || !f[2] || f[15] >= 6 || !resource(ADDR(0x418ab10) + 48*f[15], false))
            return error(out, cap, "Species unavailable");
        uint64_t spec[14] = {console_ticks()+count+1, 1, UINT64_MAX, 0x3ffffffffull, UINT64_MAX};
        init_spec(spec, id, lv, 0);
        uint64_t args[] = {0, heap, (uintptr_t)&heap, (uintptr_t)spec};
        uint64_t param = game_call(cpu, ADDR(0x83dcbc), args, 4);
        if (pointer(param) != ADDR(0x418ae40)) return error(out, cap, "Could not create a party member");
        unsigned added = invoke(cpu, 0x2b57580, party, param);
        invoke(cpu, 0x2b65508, param, 0);
        if (!added || invoke(cpu, 0x2b58424, party, 0) != count+1 || invoke(cpu, 0xd92524, UINT32_MAX, count) != (unsigned)id ||
            invoke(cpu, 0xd92d14, UINT32_MAX, count) != (unsigned)lv) return error(out, cap, "Could not verify the new party member");
        snprintf(out, cap, "{\"slot\":%u,\"species\":%d,\"level\":%d}", count+1, id, lv);
        return true;
    }
    size_t n = 1;
    out[0] = '[';
    for (unsigned i = 0; i < count; i++) {
        unsigned p = page - 1;
        unsigned species = invoke(cpu, 0xd92524, p, i);
        if (!species) continue;
        unsigned level = invoke(cpu, 0xd92d14, p, i), form = invoke(cpu, 0xd92590, p, i);
        n += snprintf(out+n, cap-n, "%s{\"slot\":%u,\"species\":%u,\"form\":%u,\"level\":%u",
                      n == 1 ? "" : ",", i+1, species, form, level);
        if (!box) {
            unsigned hp = invoke(cpu, 0xd925fc, p, i), max = invoke(cpu, 0xd92668, p, i);
            n += snprintf(out+n, cap-n, ",\"hp\":%u,\"max_hp\":%u", hp, max);
        }
        out[n++] = '}';
    }
    strcpy(out+n, "]");
    return true;
}

static bool wallet(ConsoleCall *c, char *out, size_t cap) {
    bool give = !strcmp(c->argv[0], "money.give");
    int amount = 0;
    if (c->argc != (give ? 2 : 1) || (give && !number(c->argv[1], 1, 9999999, &amount)))
        return error(out, cap, "Use money.get or money.give AMOUNT (1-9999999)");
    uint64_t misc = pointer(pointer(ADDR(0x42a6ee0)) + 0x260);
    if (!field_player(c->cpu) || pointer(misc) != ADDR(0x40f1ae0)) return error(out, cap, "Wait for a loaded save in the field");
    if (give) invoke(c->cpu, 0x10171c8, misc, amount);
    unsigned value = invoke(c->cpu, 0x10171a4, misc, 0), check;
    if (!read_at(misc + 0x6c, &check, 4) || value != check) return error(out, cap, "Could not verify money");
    snprintf(out, cap, "{\"money\":%u}", value);
    return true;
}

static bool bag(ConsoleCall *c, char *out, size_t cap) {
    bool give = !strcmp(c->argv[0], "bag.give");
    int id = 0, amount = 0;
    if (c->argc != (give ? 3 : 1) || (give && (!number(c->argv[1], 1, 1828, &id) || !number(c->argv[2], 1, 999, &amount))))
        return error(out, cap, "Use bag.list or bag.give ITEM COUNT (1-999)");
    uint64_t b = pointer(pointer(ADDR(0x42a6ee0)) + 0x280);
    if (!field_player(c->cpu) || pointer(b) != ADDR(0x40f08f8)) return error(out, cap, "Wait for a loaded satchel in the field");
    if (give) {
        unsigned pocket, limit;
        if (!item_info(c->cpu, id, &pocket, &limit) || pocket || !limit) return error(out, cap, "Choose a regular item");
        unsigned before = invoke(c->cpu, 0xfda868, b, id);
        uint64_t args[] = {b, id, amount, UINT32_MAX};
        if (!game_call(c->cpu, ADDR(0xfdb41c), args, 4) || !game_call(c->cpu, ADDR(0xfdb1d8), args, 4))
            return error(out, cap, "Cannot add that many items to this satchel");
        unsigned after = invoke(c->cpu, 0xfda868, b, id);
        if (after != before + amount) return error(out, cap, "Could not confirm the new quantity");
        snprintf(out, cap, "{\"item\":%d,\"count\":%u}", id, after);
        return true;
    }
    struct { uint16_t id, qty; } slots[675+100+70];
    if (!read_at(b+0x68, slots, sizeof slots)) return error(out, cap, "Cannot read this satchel");
    size_t n = 1;
    out[0] = '[';
    for (unsigned i = 0; i < sizeof slots / sizeof *slots; i++) {
        if (!slots[i].id || !slots[i].qty) continue;
        if (slots[i].id > 1828 || !invoke(c->cpu, 0xfda868, b, slots[i].id)) return error(out, cap, "Cannot verify the satchel");
        n += snprintf(out+n, cap-n, "%s{\"item\":%u,\"count\":%u}", n == 1 ? "" : ",", slots[i].id, slots[i].qty);
    }
    strcpy(out+n, "]");
    return true;
}

// Debugging lives in the guarded lab only. No host addresses or live writes.
// Watch compares consecutive samples of one range on the guest thread.
static bool memory(ConsoleCall *c, char *out, size_t cap) {
    bool write = !strcmp(c->argv[0], "mem.write"), watch = !strcmp(c->argv[0], "watch");
    int len = 8;
    if (c->argc < 2 || c->argc > 3 || (write && c->argc != 3))
        return error(out, cap, "Use a hex guest address, then a byte count or hex data");
    char *end;
    uint64_t addr = strtoull(c->argv[1], &end, 16);
    if (*end || addr < GUEST_LO || addr >= GUEST_HI) return error(out, cap, "Invalid guest address");
    unsigned char data[256], bytes[256];
    if (write) {
        const char *hex = c->argv[2];
        size_t n = strlen(hex);
        if (!n || n > 512 || (n & 1) || strspn(hex, "0123456789abcdefABCDEF") != n)
            return error(out, cap, "Use 1 to 256 complete hex bytes");
        len = n / 2;
        for (int i = 0; i < len; i++) bytes[i] = strtoul((char[]){hex[2*i], hex[2*i+1], 0}, NULL, 16);
    } else if (c->argc == 3 && !number(c->argv[2], 1, 256, &len))
        return error(out, cap, "Read 1 to 256 bytes");
    if (!read_at(addr, data, len)) return error(out, cap, "Guest range unavailable");
    if (write) {
        // Go through the lab's copy-on-write handling, including lab.reset.
        memcpy((void *)addr, bytes, len);
        if (!read_at(addr, data, len) || memcmp(data, bytes, len)) return error(out, cap, "Write did not match");
    }
    char hex[513];
    for (int i = 0; i < len; i++) snprintf(hex+2*i, 3, "%02x", data[i]);
    if (watch) {
        static uint64_t last;
        static char sample[513];
        static unsigned generation;
        bool same = generation == lab_generation() && last == addr && strlen(sample) == 2u*len;
        snprintf(out, cap, "{\"hex\":\"%s\",\"changed\":%s}", hex, !same ? "null" : strcmp(sample, hex) ? "true" : "false");
        last = addr;
        generation = lab_generation();
        strcpy(sample, hex);
    } else snprintf(out, cap, "\"%s\"", hex);
    return true;
}

void console_game_boot(int level) {
    if (level == 3 && getenv("CEUS_DEV") && !strcmp(getenv("CEUS_DEV"), "1") &&
        game_hook(ADDR(0x1a385b8), on_character, &character_original, "console character") &&
        game_hook(ADDR(0x1a389d8), on_create, &create_original, "console create")) {
        console_register("pokemon.near", "", "List loaded Pokémon.", CONSOLE_GAME_THREAD | CONSOLE_NEEDS_TICKS, nearby);
    }
    if (level < 3 && getenv("CEUS_DEV") && !strcmp(getenv("CEUS_DEV"), "1")) {
        console_register("mem.read", "ADDRESS [SIZE]", "Read 1 to 256 bytes at a hex guest address.", CONSOLE_GAME_THREAD, memory);
        console_register("watch", "ADDRESS [SIZE]", "Compare with the previous sample of this address.", CONSOLE_GAME_THREAD, memory);
        console_register("mem.write", "ADDRESS HEX", "Write hex bytes in the isolated lab.", CONSOLE_GAME_THREAD | CONSOLE_CHEAT, memory);
        for (unsigned i = 0; console_command(i); i++) {
            const ConsoleCommand *d = console_command(i);
            if (!strcmp(d->name, "lab.call")) console_register("call", d->args, d->help, d->flags | CONSOLE_CHEAT, d->fn);
        }
    }
    unsigned world = CONSOLE_GAME_THREAD | CONSOLE_NEEDS_WORLD;
    console_register("work.get", "NAME", "Read a saved story number.", world, event_value);
    console_register("work.set", "NAME VALUE", "Change a story number. This can break progress.", world | CONSOLE_CHEAT, event_value);
    console_register("flag.get", "NAME", "Check whether a story flag is on.", world, event_value);
    console_register("flag.set", "NAME 0|1", "Turn a story flag off or on. This can break progress.", world | CONSOLE_CHEAT, event_value);
    console_register("party.list", "", "Show party slots, levels and health.", world, team);
    console_register("box.list", "NUMBER", "List the occupants of box 1 to 32.", world, team);
    console_register("party.add", "SPECIES LEVEL", "Create a new party member in an empty slot.", world | CONSOLE_CHEAT, team);
    console_register("dex.get", "SPECIES", "Read the catch count and research rate.", world, dex);
    console_register("area.list", "", "Show area numbers for travel.", world, travel);
    console_register("area.go", "INDEX", "Request travel to another area. Check state after loading.", CONSOLE_GAME_THREAD | CONSOLE_NEEDS_TICKS | CONSOLE_CHEAT, travel);
    console_register("time.get", "", "Read the field clock.", world, field_time);
    console_register("time.set", "HOUR MINUTE", "Set the field clock using 24-hour time.", world | CONSOLE_CHEAT, field_time);
    console_register("weather.get", "", "Check the weather in this area.", world, weather);
    console_register("weather.set", "ID", "Select weather 1 to 8. Use 0 to release it.", world | CONSOLE_CHEAT, weather);
    console_register("player.pos", "", "Show your position in the field.", world, position);
    console_register("player.warp", "X Y Z", "Move nearby. Choose a safe spot on the ground.", world | CONSOLE_CHEAT, position);
    console_register("money.get", "", "Show how much money you have.", world, wallet);
    console_register("money.give", "AMOUNT", "Add money to your wallet.", world | CONSOLE_CHEAT, wallet);
    console_register("bag.list", "", "List items and counts in your satchel.", world, bag);
    console_register("bag.give", "ITEM COUNT", "Put regular items in your satchel.", world | CONSOLE_CHEAT, bag);
    console_register("data.shop", "ROW", "Read one shop catalogue entry by row number.", CONSOLE_GAME_THREAD, catalogue);
    console_register("data.drop", "ROW", "Read one field drop table by row number.", CONSOLE_GAME_THREAD, catalogue);
    console_register("evolution.check", "SPECIES [FORM]", "List evolution methods and targets.", CONSOLE_GAME_THREAD, evolution);
    console_register("text.get", "BANK ID", "Read a localized item, move, type, ability, nature or species name.", CONSOLE_GAME_THREAD, text_get);
    if (level == 1) {
        console_register("script.list", "[FIRST]", "List up to 50 script names in order.", CONSOLE_GAME_THREAD, list_scripts);
        console_register("script.check", "NAME_OR_INDEX", "Compile an installed script without running it.", CONSOLE_GAME_THREAD, script);
        if (getenv("CEUS_DEV") && !strcmp(getenv("CEUS_DEV"), "1"))
            console_register("lua", "CODE", "Run code in the lab Lua VM. Return one value.", CONSOLE_GAME_THREAD | CONSOLE_CHEAT, script);
    }
    console_register("data.move", "ID", "Look up a move's power, accuracy and uses.", CONSOLE_GAME_THREAD, move_data);
    console_register("data.item", "ID", "Look up the pocket and stack size.", CONSOLE_GAME_THREAD, item);
    console_register("pokemon.make", "SPECIES LEVEL [SEED FORM]", "Make a temporary record. Leaves your party alone.",
                     CONSOLE_GAME_THREAD, make_pokemon);
    console_register("calc.damage", "POWER LEVEL ATTACK DEFENCE [ATK_RANK DEF_RANK]",
                     "Base damage before type or weather. Ranks are -1, 0 or 1.", CONSOLE_GAME_THREAD, damage);
    console_register("calc.catch", "SPECIES LEVEL HP MAX_HP [BALL RANK STATUS]",
                     "Check the catch chance for a wild target.", CONSOLE_GAME_THREAD, capture);
    console_register("calc.exp", "BASE ENEMY_LEVEL OWN_LEVEL [FOUGHT FRIENDSHIP CAP]",
                     "Experience from a battle. Use 0 for a teammate who stayed out.", CONSOLE_GAME_THREAD, experience);
    console_register("data.species", "SPECIES [FORM]", "Look up base stats and catch rate.", CONSOLE_GAME_THREAD, stats);
    console_register("calc.stats", "SPECIES LEVEL [EFFORT NATURE FORM]", "Check all six stats with zero individual values.",
                     CONSOLE_GAME_THREAD, stats);
}
