// Ceus's side of the Ceus Mod Loader (modloader/): finds and loads its library, gives it the game (memory, registers,
// calls, hooks, files) and puts its mods in the game's settings. Without the library, or when it fails to start, the
// game starts without mods (Ceus's own internal overlays in runtime/services/fs.c still work).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "../modloader/src/cm_api.h"

// Decode a pack member with the running game's own decompressor.
bool modloader_unpack(int type, const void *packed, uint64_t packed_size, void *out, uint64_t size);

// main.c, at every boot between dispatch_init and game_hooks_boot. Mods are found and started once per process: after an
// in-place reboot the same ones go on.
void modloader_boot(void);
bool modloader_active(void);  // the library runs and there are mods: it decides about the mods' files
// main.c teardown(), right around plat_reset_guest (all guest threads stopped): keep mods' guest_alloc memory across a reboot
void modloader_guest_mem_save(void);
void modloader_guest_mem_restore(void);

const char *modloader_mods_dir(void);  // "mods" in the data folder, or CEUS_MODS_DIR
void modloader_frame(void);            // nvn/objects.c: the game's thread, once a frame
void modloader_save_written(void);     // services/fs.c: the game has committed a save

// services/fs.c, when it makes the game's file table: the mods' files with Ceus's own layers on top. How many
int modloader_files(const CmLayer *layers, int n);
const CmFile *modloader_file(int i);
int64_t modloader_read(int i, uint64_t offset, void *buf, uint64_t n);

// Layer-ownership inspection (optional on older mod loader binaries: returns NULL / false when unsupported)
int modloader_file_count(void);
const CmFileOwner *modloader_file_owner(int i);
int modloader_mod_count(void);
const MtModInfo *modloader_mod(int i);
bool modloader_mod_file_stats(int mod, CmModFileStats *out);
void modloader_log_ownership(void);

// The game's own files, for the library (services/fs.c). Valid from the making of the file table on.
int fs_game_file_count(void);
const char *fs_game_file_path(int i);
uint64_t fs_game_file_size(int i);
bool fs_game_file_read(int i, uint64_t offset, void *buf, uint64_t n);
