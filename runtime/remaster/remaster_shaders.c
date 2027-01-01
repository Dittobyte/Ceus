#include "remaster.h"
#include "remaster_grass.h"
#include "remaster_ground.h"
#include "remaster_lawn.h"
#include "../rt.h"
#include "../paths.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static const struct { const char *name, *text; } files[] = {
#include "remaster_shaders.inc"
    {NULL, NULL}
};

const char remaster_areas[] =
#include "remaster_areas.inc"
;

const char remaster_grass_ini[] =
#include "remaster_grass.inc"
;

// Zero tufts keeps the original geometry. A shared fragment alone does not
// identify the draw. World plants are diagnostic only until identified.
static const RemasterPlant plants[] = {
    {0x00fd547f658f9c0cull, 0xbced07138e86a17dull,  71, 1, 1, "0,1,1"},
    {0x3ae0ca9e686c59a1ull, 0xcbaa84bf2beb169full,  70, 0, 0, "1,0,1"},
    {0x4f07044cd2b9f4c5ull, 0xcbaa84bf2beb169full,  49, 0, 0, "1,1,0"},
    {0x6f9d7a73a5161719ull, 0x588ab4ff3e37a23eull,  69, 0, 0, "1,0,0"},
    {0x651822e5b9f9a715ull, 0x917f57bfe3d485b7ull, 157, 4, 0, "1,.3,0"},
    {0x651822e5b9f9a715ull, 0xbec121033698da79ull, 161, 4, 0, "1,.3,0"},
    {0x651822e5b9f9a715ull, 0x07687167b1c1ea6aull, 165, 4, 0, "1,.3,0"},
};

// Texture fingerprints (all levels and base only), kind, tufts and unscaled height.
static const RemasterSpecies species[] = {
    {0xc602b632e4be6b5cull, 0xb2aabc559a7085d6ull, 1, 3, 0.1914f},
    {0x3db52079b34437e4ull, 0x562c37a6192f4d8full, 1, 3, 0.1250f},
    {0xb5268bb78ddd6a79ull, 0x80e610a60eb4ad73ull, 3, 0, 0.2695f},
    {0x16eb2cf3de38d8a2ull, 0x1e603930c0cce226ull, 2, 3, 0.9219f},
    {0xdb8600ee26acc1a4ull, 0xc58710b698da149aull, 1, 3, 0.2266f},
    {0x0ea992476e5f20c4ull, 0xde1f0c108af636b8ull, 1, 3, 0.2969f},
    {0xc7136b479d044226ull, 0x715e558289af2b07ull, 2, 3, 0.9219f},
    {0x7ac80c8189409be9ull, 0xac3bcce45f749dacull, 1, 3, 0.2266f},
    {0xa61a151628176229ull, 0xc4f74775ee532a6eull, 1, 3, 0.2969f},
    {0xcb68179d0c5a5956ull, 0x61d8e1a80aed00d2ull, 1, 3, 0.2266f},
    {0x8188236d181e42a7ull, 0xad98c711eb570652ull, 3, 0, 0.4844f},
    {0xb2fa0b0e52bf35b7ull, 0x62139f1bf7e83312ull, 2, 3, 0.5781f},
    {0x04f741695fe9f82dull, 0xdbba098a05e5438full, 3, 0, 0.9727f},
    {0xc4968702a3f4700dull, 0x96182d1ce01b3c8full, 1, 3, 0.2109f},
    {0xb8ccea57be80642bull, 0x88708f3d76a0f598ull, 3, 0, 0.6836f},
    {0x772e59128512b9ebull, 0x68838ed65c9d00d1ull, 2, 3, 0.9375f},
    {0x213228db13b84375ull, 0x7a1f782326ffa986ull, 2, 3, 0.5234f},
    {0xde98aed73e66872cull, 0xc700b8240b52f329ull, 3, 0, 0.9414f},
    {0xa1721cb191869997ull, 0x5e43852456c30286ull, 3, 0, 0.9844f},
    {0xcf89d7cf7f2c7bd3ull, 0x65d777db5d30d799ull, 1, 3, 0.3359f},
    {0xb964f52713aad4cfull, 0x262989535fbde912ull, 3, 0, 1.0000f},
    {0x11f5bd38158aa70dull, 0x3862d2dc2cd1ba2dull, 1, 3, 0.1641f},
    {0x380e156b052a3f70ull, 0x4f34a81bed5f60c9ull, 2, 3, 0.9375f},
    {0xd081be31bfcb93dfull, 0x7822f93572457d36ull, 3, 0, 0.6172f},
    {0xef9e8b87c3387f98ull, 0xb12c62f6df75d167ull, 3, 0, 0.6445f},
    {0x3fd4b945fb2a85dfull, 0xcca46274d431081bull, 1, 3, 0.3203f},
    {0x4110b8e84c936bfaull, 0x28fc102525b361e5ull, 1, 3, 0.3203f},
    {0xb46e66e86c770554ull, 0x40e90bd39bbfd051ull, 1, 3, 0.2500f},
    {0xc106d48c7381ff5aull, 0x598d332fc6f997a4ull, 2, 3, 0.9375f},
    {0x727850e88b18bbf7ull, 0xb6ee5eb2003cc689ull, 1, 3, 0.2031f},
    {0xa0745d89ef27e9d9ull, 0x303b2a433286c485ull, 1, 3, 0.2500f},
    {0xe9cbe8ccda7858b6ull, 0x54cf0ee3374b4a77ull, 1, 3, 0.2812f},
    {0x4647651a85e5a4a3ull, 0xd39b2fdd0988823cull, 3, 0, 0.9648f},
    {0xc4742fb1382ff9beull, 0x411b4f7008e1058aull, 1, 3, 0.4357f},
    {0x3268fe720f6366f7ull, 0x5583ea79a9ed56aeull, 1, 3, 0.1992f},
};

const RemasterSpecies *remaster_species(uint64_t hash) {
    static uint64_t last;
    static const RemasterSpecies *found;
    if (hash == last) return found;
    last = hash;
    found = NULL;
    for (size_t i = 0; i < sizeof species / sizeof *species; i++)
        if (species[i].full == hash || species[i].base == hash) { found = &species[i]; break; }
    return found;
}

const RemasterPlant *remaster_plant(uint64_t vs, uint64_t fs) {
    for (size_t i = 0; i < sizeof plants / sizeof *plants; i++)
        if (plants[i].vs == vs && plants[i].fs == fs) return &plants[i];
    return NULL;
}

// Standard detail plants and their alpha-tested shadows. Shrubs share these
// programs, so a matching albedo in fragment texture zero is also required.
bool remaster_flower_pair(uint64_t vs, uint64_t fs) {
    switch (vs) {
    case 0xa7e73766063e39b8ull: return fs == 0x950e8ee659dadf0eull || fs == 0x247db4338312dd9aull;
    case 0x39b744f7310ac3c5ull: return fs == 0x950e8ee659dadf0eull || fs == 0xe0e5f39764c9b90bull;
    case 0x6608f1abb699fcd7ull:
    case 0x0e6062c3f6563cf7ull: return fs == 0xc8a1458b195c2276ull;
    default: return false;
    }
}

bool remaster_flower_texture(uint64_t hash, const RemasterSpecies *card) {
    // Among the original detail cards, leave the two bushes alone.
    if (card) return card->kind == 3 && card->full != 0xef9e8b87c3387f98ull && card->full != 0x4647651a85e5a4a3ull;
    static const struct { uint64_t full, base; } flowers[] = {
        {0xc25dd13d831c8844ull, 0x301b3d26bcaac3baull},
        {0xdd782ea15b2bbdfdull, 0x61415e000cc7a88eull},
        {0xf69aa5c90837aa31ull, 0x3cbc9aee5974fab6ull},
        {0x801d364c659cb028ull, 0x1fd6e820f8448273ull},
        {0xb205fa10f0073adbull, 0x2e0511b97ca1893full},
        {0x36e0789bf2cc7e39ull, 0x4cc59d68c3cb867full},
        {0x12f8df37a8f48064ull, 0xdbbcffc6e35f97e8ull},
        {0x32477cfd40b0ed9bull, 0x7e860eeea7b6ebeaull},
        {0x039ce52825601a5cull, 0xca17be197b2bfd80ull},
        {0xbf13b4df3efcf325ull, 0x4e4d73d8ddd34f3eull},
        {0xefc0a9427a35180bull, 0x6d4c6579aebd9a70ull},
        {0x9234002969dbd0a1ull, 0x926d4d2b287ef0c4ull},
        {0xc72f6d7b406557daull, 0x4e836da8f83ff7abull},
        {0xcef193ea4db89bdfull, 0xece938a63921cb77ull},
        {0x18f100a1e1fd987full, 0x113e6fe4a04f701bull},
        {0xbaf2c1e9026ee583ull, 0xf44ed8a74af52fe0ull},
        {0x86fc1669fea49b14ull, 0xc4bdd8d4b0f3f911ull},
        {0x7c43a2093e293c9cull, 0x680ab5541665d73full},
        {0x41e431d8e607b7dfull, 0x6223af316340d9baull},
    };
    for (size_t i = 0; i < sizeof flowers / sizeof *flowers; i++)
        if (hash == flowers[i].full || hash == flowers[i].base) return true;
    return false;
}

// Keep the original alpha test, holes, normal and material channels. Change
// just the albedo after the translated shader finishes.
char *remaster_grass_marker(const RemasterPlant *plant, int mode, const char *original) {
    const char *main = strstr(original, "void main()");
    if (!main) return NULL;
    size_t size = strlen(original) + 128;
    char *src = malloc(size);
    if (src) snprintf(src, size, "%.*svoid markOriginal()%s\nvoid main(){markOriginal(); c1.rgb=vec3(%s);}\n",
                      (int)(main - original), original, main + strlen("void main()"), mode == 1 ? "1,0,1" : plant->colour);
    return src;
}

typedef struct {
    uint64_t hash;
    const char *part, *file;
    int variant;
    bool debug_only;
} Replacement;

static const Replacement table[] = {
    {0x6c6c09bef447880dull, "water", "water.frag.glsl",  48},
    {0x15ee6e4857b85604ull, "water", "water.frag.glsl", 112},
    {0xd072f083a59d8e6bull, "water", "water.frag.glsl", 118},
    {0x3c8edff180bb8b01ull, "water", "water.frag.glsl", 120},
    {0x3386cff3e716f8c9ull, "water", "water.frag.glsl", 124},
    {0x6ec8fe7b3ffaefadull, "water", "water.frag.glsl", 230},
    {0x9d20f6ec71837694ull, "water", "water.frag.glsl", 248},
    {0xfa690ee422e8505full, "water", "water.frag.glsl", 254},
    {0x8be564cd92b22678ull, "water", "water.frag.glsl", 308, true},
    {0x9d6abab9f578d725ull, "water", "water.frag.glsl", 316, true},
    {0x1a0548fe9491dcadull, "water", "water.frag.glsl", 382},
};

static const char pink[] =
    "#version 460\n"
    "layout(location=0) out vec4 colour;\n"
    "layout(location=1) out vec4 auxiliary;\n"
    "void main() { colour = vec4(1,0,1,1); auxiliary = vec4(0); }\n";

enum { COUNT = sizeof table / sizeof *table };
static bool enabled[COUNT];
static int debug;
static char *source[COUNT];
static bool tried[COUNT];

// Read the whole set on a worker. Publish between frames so two draws from
// the same frame cannot see different copies of the include.
enum { FILES = sizeof files / sizeof *files };
static char *live[FILES], *pending[FILES];
static atomic_bool ready;
static uint64_t revision = 1, grass_revision = 1;

uint64_t remaster_revision(void) { return debug == 1 ? 0 : revision; }

static FILE *open_shader(const char *name) {
    char path[1200], rel[256];
    const char *root = getenv("CEUS_REMASTER_DIR");
    if (root && *root) {
        if (snprintf(path, sizeof path, "%s/shaders/%s", root, name) >= (int)sizeof path) return NULL;
        FILE *file = fopen(path, "rb");
        if (file) return file;
        snprintf(path, sizeof path, "%s/%s", root, name);
    } else {
        snprintf(rel, sizeof rel, "../runtime/remaster/shaders/%s", name);
        if (!rt_resource(NULL, rel + 3, path, sizeof path) && !rt_resource(NULL, rel, path, sizeof path)) return NULL;
    }
    return fopen(path, "rb");
}

// Raw R8 mip chain. A developer folder can replace the built-in one. Read once per boot.
void *remaster_grass_leaf(size_t bytes) {
    const char *root = getenv("CEUS_REMASTER_DIR"), *dev = getenv("CEUS_DEV");
    char path[1200];
    if (root && *root) {
        if (snprintf(path, sizeof path, "%s/grass_leaf.r8", root) >= (int)sizeof path) return remaster_grass_leaf_built_in(bytes);
    } else if (!dev || strcmp(dev, "1") ||
               (!rt_resource(NULL, "runtime/remaster/grass_leaf.r8", path, sizeof path) &&
                !rt_resource(NULL, "../runtime/remaster/grass_leaf.r8", path, sizeof path))) return remaster_grass_leaf_built_in(bytes);
    FILE *f = fopen(path, "rb");
    if (!f) return remaster_grass_leaf_built_in(bytes);
    void *data = malloc(bytes);
    if (!data || fread(data, 1, bytes, f) != bytes || fgetc(f) != EOF || ferror(f)) {
        free(data);
        data = remaster_grass_leaf_built_in(bytes);
        LOG("[remaster] cannot read grass_leaf.r8, using the built-in leaves\n");
    }
    fclose(f);
    return data;
}

void remaster_reload(void *unused) {
    for (int i = 0; files[i].name; i++) {
        FILE *file = open_shader(files[i].name);
        pending[i] = NULL; // missing file uses the embedded copy
        if (!file) continue;
        long size = fseek(file, 0, SEEK_END) ? -1 : ftell(file);
        rewind(file);
        char *buf = size >= 0 && size <= 1024 * 1024 ? malloc(size + 1) : NULL;
        if (buf && fread(buf, 1, size, file) == (size_t)size && !memchr(buf, 0, size)) {
            buf[size] = 0;
            pending[i] = buf;
        } else {
            free(buf);
            pending[i] = strdup("");
        }
        fclose(file);
    }
    atomic_store(&ready, true);
}

bool remaster_reload_due(uint64_t now_ms) {
    static int dev = -1;
    static bool loading;
    static uint64_t next;
    if (dev < 0) {
        const char *root = getenv("CEUS_REMASTER_DIR"), *flag = getenv("CEUS_DEV");
        dev = (root && *root) || (flag && !strcmp(flag, "1"));
    }
    if (!dev) return false;
    if (loading) {
        if (!atomic_load(&ready)) return false;
        loading = false;
        bool changed = false, grass_changed = false;
        for (int i = 0; files[i].name; i++) {
            if (strcmp(live[i] ? live[i] : files[i].text, pending[i] ? pending[i] : files[i].text)) {
                if (!strncmp(files[i].name, "grass", 5) || !strncmp(files[i].name, "ground", 6) ||
                    !strncmp(files[i].name, "rock.", 5) || !strncmp(files[i].name, "lawn.", 5)) grass_changed = true;
                else changed = true;
            }
            free(live[i]);
            live[i] = pending[i];
        }
        if (changed) {
            for (int i = 0; i < COUNT; i++) {
                free(source[i]);
                source[i] = NULL;
                tried[i] = false;
            }
            revision++;
        }
        if (grass_changed) grass_revision++;
        if (changed || grass_changed) LOG("[remaster] reloaded shader sources\n");
    }
    if (now_ms < next) return false;
    next = now_ms + 250;
    loading = true;
    atomic_store(&ready, false);
    return true;
}

static const char *lookup(const char *name) {
    for (int i = 0; files[i].name; i++)
        if (!strcmp(name, files[i].name)) return live[i] ? live[i] : files[i].text;
    return NULL;
}

uint64_t remaster_grass_revision(void) { return grass_revision; }

// Use the actual grass include for motion and pressure. Keep its helper
// names private when the two sets of shader functions share a stage.
char *remaster_undergrowth_vertex(char *tree) {
    const char *common = lookup("grass_common.glsl");
    const char *source = lookup("grass.vert.glsl");
    const char *include = "#include \"grass_common.glsl\"";
    const char *vertex = source ? strstr(source,include) : NULL;
    const char *body = tree ? strchr(tree, '\n') : NULL;
    char *out = NULL;
    if (common && body && vertex) {
        vertex += strlen(include);
        size_t size = strlen(tree) + strlen(common) + strlen(vertex) + 256;
        out = malloc(size);
        if (out) snprintf(out,size,
            "#version 460\n#define REMASTER_VERTEX 1\n#define UNDERGROWTH\n"
            "#define hash meadowHash\n#define cloud meadowCloud\n%s\n%s\n"
            "#undef hash\n#undef cloud\n#undef LAYER\n#undef REMASTER_VERTEX\n%s",common,vertex,body+1);
    }
    free(tree);
    return out;
}

// The painted light's passes (nvn/vulkan/light.inc). Built once per start, so the text is kept.
const char *remaster_light_source(const char *name) {
    const char *include = "#include \"light_common.glsl\"", *common = lookup("light_common.glsl");
    char file[64];
    snprintf(file, sizeof file, "%s.glsl", name);
    const char *root = getenv("CEUS_REMASTER_DIR"), *text = NULL;
    if (root && *root) {  // (a developer's copy)
        FILE *f = open_shader(file);
        char *buf = f ? calloc(1, 65536) : NULL;
        if (buf) text = fread(buf, 1, 65535, f) ? buf : NULL;
        if (f) fclose(f);
    }
    if (!text) text = lookup(file);
    const char *at = text ? strstr(text, include) : NULL;
    if (!common || !at) return NULL;
    size_t size = strlen(common) + strlen(at) + 1;
    char *out = malloc(size);
    if (out) snprintf(out, size, "%s%s", common, at + strlen(include));
    return out;
}

// Ground wraps the live translation so all material blends and hole tests
// still run. Never embed an extracted shader or write one to the source tree.
char *remaster_grass_source(const RemasterPlant *plant, bool vertex, const char *original,
                            bool flip_x, bool flip_y, bool depth_minus_one, bool leaf, bool ground_tex) {
    bool ground = plant->kind == 4;
    const char *file = ground ? "ground.frag.glsl" : vertex ? "grass.vert.glsl" : "grass.frag.glsl";
    const char *text = lookup(file);
    if (!text || strncmp(text, "#version ", 9)) return NULL;
    const char *body = strchr(text, '\n');
    if (!body) return NULL;
    body++;
    const char *game = "";
    if (ground) {
        const char *inc = "#include \"original.glsl\"";
        const char *at = strstr(body, inc);
        const char *version = original ? strstr(original, "#version ") : NULL;
        if (!at || !version || !(game = strchr(version, '\n'))) return NULL;
        body = at + strlen(inc);
    }
    const char *inc = "#include \"grass_common.glsl\"";
    const char *at = strstr(body, inc);
    const char *common = at ? lookup("grass_common.glsl") : "";
    if (!common || (at && !*common)) return NULL;
    const char *after_common = at ? at + strlen(inc) : body;
    const char *ginc = "#include \"ground_common.glsl\"";
    const char *gat = strstr(after_common, ginc);
    bool use_ground = ground && ground_tex;
    const char *gcommon = (use_ground && gat) ? lookup("ground_common.glsl") : "";
    if (!gcommon || (use_ground && gat && !*gcommon)) return NULL;
    size_t size = strlen(text) + strlen(game) + strlen(common) + strlen(gcommon) + 576;
    char *out = malloc(size);
    if (!out) return NULL;
    if (use_ground) {
        snprintf(out, size,
            "#version 460\n#define REMASTER_VARIANT %d\n#define REMASTER_VERTEX %d\n#define REMASTER_DEPTH 0\n"
            "#define REMASTER_KIND %d\n#define REMASTER_TUFTS %d\n#define REMASTER_FLIP_X %d\n"
            "#define REMASTER_FLIP_Y %d\n#define REMASTER_DEPTH_MINUS_ONE %d\n#define REMASTER_LEAF %d\n"
            "#define REMASTER_GROUND 1\n"
            "%s%s%s%.*s%s\n%.*s%s\n%s",
            plant->variant, vertex, plant->kind, plant->tufts, flip_x, flip_y, depth_minus_one, leaf,
            "#define main originalGround\n", game, "\n#undef main\n",
            at ? (int)(at - body) : 0, body, common,
            gat ? (int)(gat - after_common) : 0, after_common, gcommon,
            gat ? gat + strlen(ginc) : after_common);
    } else {
        snprintf(out, size,
            "#version 460\n#define REMASTER_VARIANT %d\n#define REMASTER_VERTEX %d\n#define REMASTER_DEPTH 0\n"
            "#define REMASTER_KIND %d\n#define REMASTER_TUFTS %d\n#define REMASTER_FLIP_X %d\n"
            "#define REMASTER_FLIP_Y %d\n#define REMASTER_DEPTH_MINUS_ONE %d\n#define REMASTER_LEAF %d\n"
            "%s%s%s%.*s%s\n%.*s%s",
            plant->variant, vertex, plant->kind, plant->tufts, flip_x, flip_y, depth_minus_one, leaf,
            ground ? "#define main originalGround\n" : "", game, ground ? "\n#undef main\n" : "",
            at ? (int)(at - body) : 0, body, common,
            gat ? (int)(gat - after_common) : 0, after_common,
            gat ? gat + strlen(ginc) : after_common);
    }
    return out;
}

char *remaster_lawn_source(bool vertex, bool depth_only, bool flip_x, bool flip_y, bool depth_minus_one) {
    const char *text = lookup(vertex ? "lawn.vert.glsl" : "lawn.frag.glsl");
    if (!text || strncmp(text, "#version ", 9)) return NULL;
    const char *body = strchr(text, '\n');
    if (!body) return NULL;
    body++;
    const char *inc = "#include \"grass_common.glsl\"";
    const char *at = strstr(body, inc);
    const char *common = at ? lookup("grass_common.glsl") : "";
    if (!common || (at && !*common)) return NULL;
    size_t size = strlen(text) + strlen(common) + 320;
    char *out = malloc(size);
    if (!out) return NULL;
    snprintf(out, size,
        "#version 460\n#define REMASTER_VERTEX %d\n#define REMASTER_DEPTH %d\n"
        "#define REMASTER_FLIP_X %d\n#define REMASTER_FLIP_Y %d\n#define REMASTER_DEPTH_MINUS_ONE %d\n"
        "%.*s%s\n%s",
        vertex ? 1 : 0, depth_only ? 1 : 0, flip_x ? 1 : 0, flip_y ? 1 : 0, depth_minus_one ? 1 : 0,
        at ? (int)(at - body) : 0, body, common,
        at ? at + strlen(inc) : body);
    return out;
}

char *remaster_rock_source(bool vertex, const char *original) {
    const char *text = lookup(vertex ? "rock.vert.glsl" : "rock.frag.glsl");
    if (!text || strncmp(text, "#version ", 9) || !original) return NULL;
    const char *body = strchr(text, '\n');
    if (!body) return NULL;
    body++;
    const char *inc_orig = "#include \"original.glsl\"";
    const char *at_orig = strstr(body, inc_orig);
    const char *version = strstr(original, "#version ");
    const char *game = version ? strchr(version, '\n') : NULL;
    if (!at_orig || !game) return NULL;
    body = at_orig + strlen(inc_orig);
    const char *inc_grass = "#include \"grass_common.glsl\"";
    const char *at_grass = strstr(body, inc_grass);
    const char *grass_common = at_grass ? lookup("grass_common.glsl") : "";
    if (!grass_common || (at_grass && !*grass_common)) return NULL;
    const char *after_grass = at_grass ? at_grass + strlen(inc_grass) : body;
    const char *inc_ground = "#include \"ground_common.glsl\"";
    const char *at_ground = strstr(after_grass, inc_ground);
    const char *ground_common = at_ground ? lookup("ground_common.glsl") : "";
    if (!ground_common || (at_ground && !*ground_common)) return NULL;
    const char *orig_fn = vertex ? "originalRockVert" : "originalRockFrag";
    size_t size = strlen(text) + strlen(game) + strlen(grass_common) + strlen(ground_common) + 256;
    char *out = malloc(size);
    if (!out) return NULL;
    snprintf(out, size,
        "#version 460\n#define REMASTER_VERTEX %d\n#define REMASTER_GROUND 1\n"
        "#define main %s\n%s\n#undef main\n%.*s%s\n%.*s%s\n%s",
        vertex ? 1 : 0, orig_fn, game,
        at_grass ? (int)(at_grass - body) : 0, body, grass_common,
        at_ground ? (int)(at_ground - after_grass) : 0, after_grass, ground_common,
        at_ground ? at_ground + strlen(inc_ground) : after_grass);
    return out;
}

static char *expand(const Replacement *r) {
    const char *text = lookup(r->file);
    if (!text || strncmp(text, "#version ", 9)) return NULL;
    const char *body = strchr(text, '\n');
    if (!body) return NULL;
    body++;
    const char *include = strstr(body, "#include \"common.glsl\"");
    const char *common = include ? lookup("common.glsl") : "";
    if (!common || (include && !*common)) return NULL;
    size_t size = strlen(text) + strlen(common) + 64;
    char *out = malloc(size);
    if (!out) return NULL;
    int n = snprintf(out, size, "%.*s#define REMASTER_VARIANT %d\n", (int)(body - text), text, r->variant);
    if (include)
        snprintf(out + n, size - n, "%.*s%s\n%s", (int)(include - body), body, common, include + strlen("#include \"common.glsl\""));
    else strcpy(out + n, body);
    return out;
}

bool remaster_shaders_enabled(void) {
    bool any = false;
    for (int i = 0; i < COUNT; i++) {
        enabled[i] = i && !strcmp(table[i].part, table[i - 1].part) ? enabled[i - 1] : remaster_on(table[i].part);
        any |= enabled[i];
    }
    return any;
}

void remaster_shaders_debug(int mode) { debug = mode; }

const char *remaster_fragment(uint64_t hash, const char *original) {
    if (!original || !hash) return NULL;
    for (int i = 0; i < COUNT; i++) {
        if (table[i].hash != hash || !enabled[i]) continue;
        if (debug == 1) return pink;
        if (table[i].debug_only) return NULL;
        if (!tried[i]) {
            tried[i] = true;
            source[i] = expand(&table[i]);
            if (!source[i]) LOG("[remaster] cannot expand %s, using original\n", table[i].file);
        }
        return source[i];
    }
    return NULL;
}

static const char *find_embedded_shader(const char *name) {
    for (size_t i = 0; files[i].name; ++i)
        if (!strcmp(files[i].name, name)) return files[i].text;
    return NULL;
}

char *remaster_particles_source(bool vertex) {
    const char *src = find_embedded_shader(vertex ? "particles.vert.glsl" : "particles.frag.glsl");
    if (!src) return NULL;
    if (vertex) return strdup(src);
    const char *inc = find_embedded_shader("falling_ink.glsl");
    const char *tag = "#include \"falling_ink.glsl\"";
    const char *at = strstr(src, tag);
    if (!at || !inc) return strdup(src);
    // Strip GL_GOOGLE_include_directive since we inline falling_ink.glsl directly.
    size_t pre = (size_t)(at - src), ilen = strlen(inc), post = strlen(at + strlen(tag));
    char *out = malloc(pre + ilen + post + 1);
    if (!out) return NULL;
    memcpy(out, src, pre);
    memcpy(out + pre, inc, ilen);
    memcpy(out + pre + ilen, at + strlen(tag), post + 1);
    char *ext = strstr(out, "#extension GL_GOOGLE_include_directive : enable");
    if (ext) memset(ext, ' ', strlen("#extension GL_GOOGLE_include_directive : enable"));
    return out;
}
