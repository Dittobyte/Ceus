// The merge engine: several mods' versions of one game file become one. Each kind of file (cm_merge.c, k_kinds) is compared
// with the game's original value by value, so mods that change different things in the same file work together. Plain C11: no
// Ceus, no game, no globals, no threads. Every function may run on several threads at once if the callbacks may.
#ifndef CM_MERGE_H
#define CM_MERGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { const uint8_t *data; uint64_t size; } CmBlob;

enum { CM_FILE, CM_CHANGES };                         // a whole file; a changes file (TOML: single values by name)
typedef struct { const char *mod; int kind; CmBlob data; } CmInput;

// Two mods set the same thing differently: the later one (winner) is used. Valid during the call only.
// what: the setting, label, entry or lines; "the whole file" where the kind of file can't be taken apart.
typedef struct { const char *path, *what, *winner, *loser; } CmConflict;

// `who` for CmHost.other; 0 and up: the mod that gave in[who]
enum { CM_ORIGINAL = -1, CM_FINAL = -2 };             // the game's own file; what the game gets in the end (merged)

// Any of the callbacks may be NULL.
typedef struct {
    void *user;
    void (*conflict)(void *user, const CmConflict *c);
    // Something about one mod's input the player or its author should know, without the path. A damaged input is left out, the
    // rest goes on.
    void (*note)(void *user, const char *mod, const char *text);
    // A second file this one needs: a message file's (.dat) labels are in the .tbl beside it. False: there is none (for a
    // mod: it doesn't bring its own). *out must stay valid until cm_merge returns. CM_FINAL is only asked for a .tbl, from a
    // .dat's merge, and a .tbl's merge asks for nothing: no loops.
    bool (*other)(void *user, int who, const char *path, CmBlob *out);
    // Unpacks one pack entry (type 3 = Oodle). Only used when a mod's pack looks recompressed as a whole, to find what it really
    // changed; without it such a pack's entries give way to other mods'.
    bool (*unpack)(void *user, int type, const void *packed, size_t packed_size, void *out, size_t out_size);
} CmHost;

enum { CM_OK = 0, CM_NOTHING = -1, CM_NO_MEMORY = -2 };

// path: in the game, with '/'. original.data NULL: the game has no such file. in: load order, the last one wins.
// CM_OK: *out is malloc'd (free() it), a copy of the original where no mod changes anything. CM_NOTHING: there is no usable
// file at all (no original and no usable whole file).
int cm_merge(const char *path, CmBlob original, const CmInput *in, int n, const CmHost *host, uint8_t **out, uint64_t *out_size);

// This kind of file is merged value by value or entry by entry (others: by bytes or lines, or the last one wins).
bool cm_can_merge(const char *path, CmBlob original);
// Changes files work for it. The original isn't needed: the path decides.
bool cm_takes_changes(const char *path);
// A changes file for `path` is also an input (CM_CHANGES, same mod, same place in the order) of the path written to buf:
// new labels in a message file's changes go into its .tbl. False: only for `path` itself.
bool cm_changes_also(const char *path, char *buf, size_t n);

// All values of a file as a changes file (TOML, malloc'd): how a mod's author finds the names. For the kinds that take changes
// files. It holds the game's own values and text: for the author's screen, never for a mod.
int cm_show(const char *path, CmBlob file, const CmHost *host, uint8_t **out, uint64_t *out_size);

// ---------------------------------------------------------------- packs (.gfpak), without loading them

uint64_t cm_path_hash(const char *path);              // how packs name their files: FNV-1a 64 with the engine's start value

// Reads exactly `size` bytes. source 0: the original, 1..n: in[source - 1].
typedef bool (*CmReadFn)(void *user, int source, uint64_t offset, void *buf, uint64_t size);

typedef struct { const char *mod; uint64_t size; } CmPackInput;
// A file from the pack which is served loose instead: its entry gets the unpacked size 0, which sends the game to the loose
// file. mod: who brings it. before: how many of in[] load before that mod. A pack that loads later and changed that entry
// itself wins over the loose file (a conflict): its entry stays.
typedef struct { uint64_t hash; const char *mod; int before; } CmLoose;

// A piece of the finished pack. source -1: `mem`, otherwise as in CmReadFn. In order, without gaps.
typedef struct { uint64_t at, size; int source; uint64_t offset; const uint8_t *mem; } CmRange;
typedef struct {
    uint64_t size;
    const CmRange *ranges;
    int n_ranges;
    int replaced, added, hidden;                      // entries taken from mods, new ones, ones sent to a loose file
} CmPack;

// n may be 0 (only loose files). original_size 0: the game has no such pack. The result's ranges refer to the same sources:
// keep them readable. Entries are compared as they are packed; nothing is unpacked. Free with cm_pack_free.
int cm_merge_pack(const char *path, uint64_t original_size, const CmPackInput *in, int n, const CmLoose *loose, int n_loose,
                  CmReadFn read, void *read_user, const CmHost *host, CmPack **out);
// Any part of the finished pack. False: outside of it, or `read` failed.
bool cm_pack_read(const CmPack *pack, CmReadFn read, void *read_user, uint64_t offset, void *buf, uint64_t size);
void cm_pack_free(CmPack *pack);

typedef struct { uint64_t hash, offset; uint32_t size, packed; uint16_t level, type; } CmPackEntry;
// All entries of one pack (malloc'd), for an index or to unpack one: level 0 = stored as it is, type 3 = Oodle.
// Returns how many, -1: not a pack. Only the tables are read.
int cm_pack_list(uint64_t pack_size, CmReadFn read, void *read_user, int source, CmPackEntry **out);

#ifdef __cplusplus
}
#endif
#endif
