// The list of game files the mods change: which bytes the game gets for each path (cm_files.c). Internal to the library.
#ifndef CM_FILES_H
#define CM_FILES_H

#include "cm_api.h"
#include "mt_loader.h"

void cm_files_init(MtLoader *loader, const CmHostApi *host);
// The game's own files by path, also those inside packs: for patches and changes. -1: no such file / can't read it
int64_t cm_original_size(void *user, const char *path);
int64_t cm_original_read(void *user, const char *path, uint64_t offset, void *buf, uint64_t n);
int cm_original_has(void *user, const char *path);

// The names and values of the game's files as changes files, to <out_dir>/<path>.toml. what: paths with '|' between them; one
// that ends with '/': everything below it
void cm_files_show(const char *what, const char *out_dir);

int cm_files_build(const CmLayer *layers, int n);
const CmFile *cm_files_at(int i);
const CmFileOwner *cm_file_owner_at(int i);
bool cm_mod_file_stats(int mod, CmModFileStats *out);
int64_t cm_files_read(int i, uint64_t offset, void *buf, uint64_t n);
int cm_clash_count(void);
const CmClash *cm_clash_at(int i);

#endif
