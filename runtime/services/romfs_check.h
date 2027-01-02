// Pure C11 RomFS integrity validation (dir_hash root reachability) and gap-only zeroing helpers.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// Switch RomFS root directory hash: parent = 0, name = "" -> 0 ^ 123456789u = 0x075bcd15u.
#define ROMFS_ROOT_DIR_HASH 0x075bcd15u
#define ROMFS_EMPTY_ENTRY   0xFFFFFFFFu
#define ROMFS_DIR_HDR_SIZE  0x18u
#define ROMFS_DIR_HASH_NEXT 0x10u
#define ROMFS_DIR_NAME_LEN  0x14u
#define ROMFS_HASH_MAX_STEPS 65536u

// Validate that the RomFS root directory entry (offset 0, parent == 0, name_len == 0) is reachable
// from its hash bucket in dir_hash via the singly-linked hash_next chain in dir_meta.
// Directory entry layout (0x18-byte header + aligned name):
//   +0x00 u32 parent
//   +0x04 u32 sibling
//   +0x08 u32 child
//   +0x0C u32 file
//   +0x10 u32 hash_next
//   +0x14 u32 name_len
static inline bool romfs_check_root_dir_hash(const uint32_t *dir_hash, uint32_t nbuckets,
                                             const uint8_t *dir_meta, uint64_t dir_meta_sz,
                                             uint32_t *root_bucket_out, uint32_t *first_entry_out) {
    if (root_bucket_out) *root_bucket_out = 0;
    if (first_entry_out) *first_entry_out = ROMFS_EMPTY_ENTRY;
    if (!dir_hash || nbuckets == 0 || !dir_meta || dir_meta_sz < ROMFS_DIR_HDR_SIZE) return false;

    uint32_t bucket = ROMFS_ROOT_DIR_HASH % nbuckets;
    uint32_t cur = dir_hash[bucket];
    if (root_bucket_out) *root_bucket_out = bucket;
    if (first_entry_out) *first_entry_out = cur;

    for (uint32_t step = 0; step < ROMFS_HASH_MAX_STEPS && cur != ROMFS_EMPTY_ENTRY; step++) {
        if (cur % 4 || (uint64_t)cur > dir_meta_sz - ROMFS_DIR_HDR_SIZE) return false;
        if (cur == 0u) {
            uint32_t parent = 0, name_len = 0;
            memcpy(&parent, dir_meta + 0, 4);
            memcpy(&name_len, dir_meta + ROMFS_DIR_NAME_LEN, 4);
            return parent == 0u && name_len == 0u;
        }
        uint32_t len;
        memcpy(&len, dir_meta + cur + ROMFS_DIR_NAME_LEN, 4);
        if (!len || len > dir_meta_sz - cur - ROMFS_DIR_HDR_SIZE) return false;
        uint32_t next = ROMFS_EMPTY_ENTRY;
        memcpy(&next, dir_meta + cur + ROMFS_DIR_HASH_NEXT, 4);
        cur = next;
    }
    return false;
}

static inline uint32_t romfs_hash(uint32_t parent, const char *name, uint32_t len) {
    uint32_t hash = parent ^ 123456789;
    for (uint32_t i = 0; i < len; i++) { hash = (hash >> 5) | (hash << 27); hash ^= (uint8_t)name[i]; }
    return hash;
}

// Only recover a duplicated bucket head. Replay directory insertion in packed order,
// requiring every collision link and every other bucket to agree with the image.
// The caller owns a private table. Leave it untouched on any inconsistency.
static inline bool romfs_recover_root(uint32_t *heads, uint32_t count, const uint8_t *meta, uint64_t size) {
    if (!heads || !count || count > (64u << 20) / 4 || !meta || size < ROMFS_DIR_HDR_SIZE ||
        size > (256u << 20) || size % 4) return false;
    uint32_t root = ROMFS_ROOT_DIR_HASH % count;
    if (heads[root] == ROMFS_EMPTY_ENTRY) return false;
    uint32_t *expected = malloc(count * sizeof *expected);
    if (!expected) return false;
    memset(expected, 0xff, count * sizeof *expected);
    bool duplicate = false, ok = false;
    for (uint32_t off = 0; off < size;) {
        if (size - off < ROMFS_DIR_HDR_SIZE) goto done;
        uint32_t parent, next, len;
        memcpy(&parent, meta + off, 4);
        memcpy(&next, meta + off + ROMFS_DIR_HASH_NEXT, 4);
        memcpy(&len, meta + off + ROMFS_DIR_NAME_LEN, 4);
        if (len > size - off - ROMFS_DIR_HDR_SIZE ||
            (off == 0 ? (parent || len) : (!len || parent >= off || parent % 4))) goto done;
        const char *name = (const char *)meta + off + ROMFS_DIR_HDR_SIZE;
        uint32_t bucket = romfs_hash(parent, name, len) % count;
        if (next != expected[bucket]) goto done;
        expected[bucket] = off;
        off += ROMFS_DIR_HDR_SIZE + ((len + 3) & ~3u);
    }
    for (uint32_t i = 0; i < count; i++) {
        if (i == root) continue;
        if (heads[i] != expected[i]) goto done;
        if (heads[i] == heads[root]) duplicate = true;
    }
    if (duplicate && romfs_check_root_dir_hash(expected, count, meta, size, NULL, NULL)) {
        heads[root] = expected[root];
        ok = true;
    }
done:
    free(expected);
    return ok;
}

// Cursor for gap-only zeroing when assembling a virtual RomFS read [off, off + n) from sorted,
// non-overlapping regions (header, file slices, tables). Uncovered gaps between covered intervals
// and after the last covered interval are zeroed without touching covered bytes.
typedef struct {
    uint8_t *dst;
    uint64_t off;
    uint64_t end;
    uint64_t pos;
} RomfsGapCursor;

static inline void romfs_gap_init(RomfsGapCursor *c, uint8_t *dst, uint64_t off, uint64_t n) {
    c->dst = dst;
    c->off = off;
    c->end = off + n;
    c->pos = off;
}

static inline void romfs_gap_cover(RomfsGapCursor *c, uint64_t a, uint64_t b) {
    if (a < c->off) a = c->off;
    if (b > c->end) b = c->end;
    if (a >= b) return;
    if (a > c->pos) memset(c->dst + (c->pos - c->off), 0, (size_t)(a - c->pos));
    if (b > c->pos) c->pos = b;
}

static inline void romfs_gap_finish(RomfsGapCursor *c) {
    if (c->pos < c->end) {
        memset(c->dst + (c->pos - c->off), 0, (size_t)(c->end - c->pos));
        c->pos = c->end;
    }
}

#ifdef __cplusplus
}
#endif
