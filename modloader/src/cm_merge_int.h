// The merge engine's shared parts (cm_merge.c) and its kinds. Not for users of the library.
#ifndef CM_MERGE_INT_H
#define CM_MERGE_INT_H

#include "cm_merge.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct CmBlock CmBlock;
struct MtToml;

// One merge. Everything is allocated in its arena and freed at once; out of memory jumps out.
typedef struct Cm {
    const char *path;
    const CmHost *host;
    int depth;              // archives in archives
    CmBlob base;            // the original, or the first mod's file where the game has none
    const char *base_by;    // NULL: the game's; otherwise the mod whose file is the base
    const CmInput *in;      // the usable inputs, load order, without files equal to the base
    const int *who;         // their numbers in the caller's list, for CmHost.other
    int n;
    CmBlock *blocks;
    struct MtToml **tomls;
    int n_tomls;
    jmp_buf oom;
} Cm;

void *cm_alloc(Cm *c, uint64_t n);                                       // zeroed; never NULL
char *cm_fmt(Cm *c, const char *fmt, ...);
void cm_note(Cm *c, const char *mod, const char *fmt, ...);
void cm_conflict(Cm *c, const char *what, const char *winner, const char *loser);
bool cm_other(Cm *c, int who, const char *path, CmBlob *out);

// A growing output
typedef struct { uint8_t *p; uint64_t n, cap; } CmBuf;
void cm_put(Cm *c, CmBuf *b, const void *p, uint64_t n);                 // p NULL: zeros
void cm_align(Cm *c, CmBuf *b, uint64_t to);
void cm_put_str(Cm *c, CmBuf *b, const char *s);
void cm_put_quoted(Cm *c, CmBuf *b, const char *s, uint64_t n);          // as a TOML string

// Names -> numbers
typedef struct { const void *key; uint32_t len, extra; int value; } CmSlot;
typedef struct { CmSlot *slots; uint32_t cap, n; } CmMap;
void cm_map_init(Cm *c, CmMap *m, uint32_t expect);
int cm_map_get(const CmMap *m, const void *key, uint32_t len, uint32_t extra);   // -1: not there
void cm_map_put(Cm *c, CmMap *m, const void *key, uint32_t len, uint32_t extra, int value);

// One value several mods may set. by: who set it last (NULL: nobody).
typedef struct { const void *p; uint64_t n; const char *by; } CmCell;
bool cm_same(const CmCell *cell, const void *p, uint64_t n);
void cm_set(Cm *c, CmCell *cell, const void *p, uint64_t n, const char *by, const char *what);

// Little endian, checked against the file's size
static inline bool cm_has(CmBlob b, uint64_t at, uint64_t n) { return at <= b.size && n <= b.size - at; }
static inline uint16_t cm_r16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t cm_r32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline uint64_t cm_r64(const uint8_t *p) { return cm_r32(p) | (uint64_t)cm_r32(p + 4) << 32; }
static inline void cm_w16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static inline void cm_w32(uint8_t *p, uint32_t v) { cm_w16(p, (uint16_t)v), cm_w16(p + 2, (uint16_t)(v >> 16)); }
static inline void cm_w64(uint8_t *p, uint64_t v) { cm_w32(p, (uint32_t)v), cm_w32(p + 4, (uint32_t)(v >> 32)); }
static inline uint64_t cm_up(uint64_t v, uint64_t to) { return (v + to - 1) / to * to; }
uint64_t cm_hash(const void *p, uint64_t n);                             // FNV-1a 64, the engine's start value
bool cm_ends(const char *s, const char *end);

// A changes file, parsed. NULL: damaged (already noted). quiet: don't say so.
const struct MtToml *cm_changes(Cm *c, const CmInput *in, bool quiet);

// A kind of file. valid: the file can be read (decides for the original, checks each mod's). merge: *out may be arena memory.
// show: the file's values as a changes file, NULL if the kind has none. settled (optional): one mod's file alone may be used as
// it is. New kinds (tables with a known schema...) are one more line in k_kinds.
typedef struct CmKind {
    const char *name;
    bool (*is)(const char *path);                                        // by path; NULL: any path, valid() decides
    bool (*valid)(Cm *c, const char *path, CmBlob b);
    void (*merge)(Cm *c, CmBlob *out);
    void (*show)(Cm *c, CmBuf *out);
    bool (*settled)(Cm *c, int input);
    bool changes, own;                                                   // takes changes files; merged by values or entries
} CmKind;

bool cm_config_is(const char *path);
bool cm_config_valid(Cm *c, const char *path, CmBlob b);
void cm_config_merge(Cm *c, CmBlob *out);
void cm_config_show(Cm *c, CmBuf *out);

bool cm_message_is(const char *path);
bool cm_message_valid(Cm *c, const char *path, CmBlob b);
void cm_message_merge(Cm *c, CmBlob *out);
void cm_message_show(Cm *c, CmBuf *out);
bool cm_message_settled(Cm *c, int input);
bool cm_labels_is(const char *path);
bool cm_labels_valid(Cm *c, const char *path, CmBlob b);
void cm_labels_merge(Cm *c, CmBlob *out);

bool cm_sarc_valid(Cm *c, const char *path, CmBlob b);
void cm_sarc_merge(Cm *c, CmBlob *out);

int cm_merge_depth(const char *path, CmBlob original, const CmInput *in, int n, const CmHost *host, int depth, uint8_t **out,
                   uint64_t *out_size);
// For code outside of cm_merge (packs) which uses the arena: run(c, arg), then everything is freed. False: out of memory.
bool cm_with_arena(const char *path, const CmHost *host, void (*run)(Cm *c, void *arg), void *arg);

#endif
