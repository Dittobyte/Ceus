// The interface between Ceus and the Ceus Mod Loader (ceus-modloader.dll / libceus-modloader.so). The library has its own
// version and releases (modloader/VERSION): a player may have a newer one than the one Ceus came with, or the other way round.
//
// Both structs only ever grow at the end, and `size` says how much of one is there: check it before using a newer field.
// CM_INTERFACE changes only when something here stops working as it did. MtBackend, MtModInfo and MtSettingInfo are Modtopia's
// (modloader/core/include/modtopia/modtopia_host.h) and grow the same way.
//
// Order of calls: ceus_modloader, start (before the game's threads run), files (each time the game's file system is made),
// then read, dispatch (any thread) and frame, save_written (the game's thread). The mod list and settings: one thread at a time.
#ifndef CM_API_H
#define CM_API_H

#include <stdbool.h>
#include <stdint.h>

#include "../core/include/modtopia/modtopia_host.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CM_INTERFACE 1u

typedef struct {
    uint32_t size, interface_version;                     // sizeof(CmHostApi), CM_INTERFACE as the host was built
    const MtBackend *backend;                     // copied. hook_built_in, game_has_file, game_file_size and game_read are the library's
    const char *mods_dir, *config_dir;            // config_dir NULL: config/ beside the mods folder
    const char *launcher_order, *launcher_off;    // legacy ceus.ini mods_order and mods_off for one-time import into mods/mods.toml

    // The game's own files, by number. Callbacks get backend->user.
    int (*file_count)(void *user);
    const char *(*file_path)(void *user, int i);  // "bin/...": valid until the next `files`
    uint64_t (*file_size)(void *user, int i);
    bool (*file_read)(void *user, int i, uint64_t offset, void *buf, uint64_t n);  // exactly n bytes, any thread
    // Unpacks an entry of a .gfpak (type: the pack's number for the method) into exactly `size` bytes. NULL: it can't
    bool (*unpack)(void *user, int type, const void *packed, uint64_t packed_size, void *out, uint64_t size);

    // A stop at the game function at addr, which calls `dispatch`. NULL: there is one; otherwise why there can't be
    const char *(*hook)(void *user, uint64_t addr);
} CmHostApi;

// One of Ceus's own folders of game files (controller prompts, a randomizer seed)
typedef struct { const char *name, *root; } CmLayer;

// A file the game gets from the mods, in place of its own or in addition
typedef struct {
    const char *path;                             // in the game
    uint64_t size;
    const char *host;                             // served as it is from this file: Ceus may read it itself. NULL: only `read` has it
} CmFile;

// Two mods wanted different things in the same place
typedef struct { const char *path, *what, *winner, *loser; } CmClash;

// Who owns a resolved game file in the last `files` list
typedef struct {
    const char *path;                             // in the game (matches CmFile.path)
    const char *owner_id;                         // winning mod id, or NULL for a Ceus built-in layer
    const char *owner_name;                       // winning mod or layer name
    int contributors;                             // total number of mods/layers touching this file
    bool merged;                                  // true if file was merged from multiple sources rather than single-winner replacement
    bool from_layer;                              // true if won by a Ceus built-in layer
} CmFileOwner;

// Per-mod file ownership summary from the last `files` call
typedef struct {
    int active;                                   // files this mod owns outright or participates in via merge
    int merged;                                   // files where this mod was merged with others
    int shadowed;                                 // files this mod provided that were completely overridden without merging
    int new_files;                                // files added by this mod that did not exist in the base game
} CmModFileStats;

typedef struct {
    uint32_t size, interface_version;
    const char *version;                          // modloader/VERSION

    // Finds the mods and starts their code. How many mods there are, -1: the host's struct can't be used. Once per process
    int (*start)(const CmHostApi *host);

    // The final list, sorted by path; every earlier list is gone. layers: Ceus's own, the first one wins, all win over mods
    int (*files)(const CmLayer *layers, int n);
    const CmFile *(*file)(int i);
    int64_t (*read)(int i, uint64_t offset, void *buf, uint64_t n);  // how many bytes, -1: an error

    int (*dispatch)(uint64_t site, void *host_ctx);  // MT_HANDLED: the game's function doesn't run
    void (*frame)(void);
    void (*save_written)(void);

    int (*mod_count)(void);
    const MtModInfo *(*mod)(int i);               // those that load first, in load order
    int (*mod_enable)(const char *id, int on);    // these three: from the next start on
    int (*mod_allow)(const char *id);             // lets a held mod's code run
    int (*mod_move)(const char *id, int delta);

    int (*setting_count)(int mod);
    const MtSettingInfo *(*setting)(int mod, int i);
    double (*setting_get)(int mod, int i);
    int (*setting_set)(int mod, int i, double value);

    int (*clash_count)(void);                     // of the last `files`
    const CmClash *(*clash)(int i);
    double (*setting_default)(int mod, int i);

    const CmFileOwner *(*file_owner)(int i);      // aligned with `file(i)` index 0..n-1
    bool (*mod_file_stats)(int mod, CmModFileStats *out);  // for `mod` index 0..mod_count()-1
} CmLoaderApi;

// The library's one export. NULL: it can't work with a host of this interface
typedef const CmLoaderApi *(*CmLoaderFn)(uint32_t host_interface);
#define CM_LOADER_SYMBOL "ceus_modloader"

#ifdef __cplusplus
}
#endif
#endif
