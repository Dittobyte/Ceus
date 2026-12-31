// The painted ground leaves (runtime/remaster/grass_leaf.r8), built into the executable: docs/remaster/grass.md.
#include "remaster.h"
#include "remaster_grass.h"
#include <stdlib.h>
#include <string.h>

static const uint64_t leaf[] = {
#include "remaster_leaf.inc"
};

void *remaster_grass_leaf_built_in(size_t bytes) {
    void *data = bytes <= sizeof leaf ? malloc(bytes) : NULL;
    if (data) memcpy(data, leaf, bytes);
    return data;
}
