// Included from fs.c. Keep the original pack on disk. Only its small index
// and changed placement members need memory. Every other range is read from
// the original image. Any overlay of a required pack takes precedence.
#include "../remaster/remaster_tree_density.h"
#include "../remaster/remaster_trees.h"
#include "../remaster/remaster_tree_variety.h"

typedef struct {
    RomFile *file;
    uint64_t off, bytes, index_size, entries, hashes;
    uint32_t count;
    uint8_t *index;
} TreePack;
typedef struct {
    TreePack packs[8];
    size_t n;
} TreeInputs;
typedef struct {
    TreePack terrain;
    uint8_t *tail;
    size_t size;
    RemasterTreeField field;
} TreeArchive;
// Slots 0..5 are the field packs. Slot 6 is the shared resident pack.
enum { TREE_RESIDENT = 6 };
static TreeArchive tree_archives[7];

static uint32_t tree_u32(const void *p) {
    uint32_t v;
    memcpy(&v,p,sizeof v);
    return v;
}
static uint64_t tree_u64(const void *p) {
    uint64_t v;
    memcpy(&v,p,sizeof v);
    return v;
}

static uint64_t tree_hash(const uint8_t *bytes, size_t n, uint64_t seed) {
    for (size_t i = 0; i < n; ++i) seed = (seed ^ bytes[i]) * UINT64_C(1099511628211);
    return seed;
}

// After the mod loader, a changed file points to an overlay in the new
// metadata. Never build an archive on top of a different placement source.
static RomFile *tree_source_file(const char *path) {
    for (int i = 0; i < rom_nfiles; ++i) {
        RomFile *f = &rom_files[i];
        if (strcmp(path, f->path)) continue;
        if (ov_meta && tree_u64(ov_meta + f->meta + 8) != f->off - rom_data_off) return NULL;
        return f;
    }
    return NULL;
}

static TreePack *tree_pack(TreeInputs *in, const char *path) {
    for (size_t i = 0; i < in->n; ++i)
        if (!strcmp(in->packs[i].file->path,path)) return &in->packs[i];
    if (in->n >= sizeof in->packs / sizeof *in->packs) return NULL;
    RomFile *file = tree_source_file(path);
    uint8_t h[40];
    if (!file || file->size < sizeof h || base_pread(h,sizeof h,file->off) != sizeof h ||
        memcmp(h,"GFLXPACK",8)) return NULL;
    uint32_t n = tree_u32(h+16);
    uint64_t entries = tree_u64(h+24), hashes = tree_u64(h+32);
    if (!n || n > 65536 || entries < sizeof h || hashes < sizeof h ||
        entries > file->size || n*24 > file->size - entries ||
        hashes > file->size || n*8 > file->size - hashes) return NULL;
    size_t end = entries+24*n > hashes+8*n ? entries+24*n : hashes+8*n;
    if (end > (8u<<20)) return NULL;
    uint8_t *index = malloc(end);
    if (!index || base_pread(index,end,file->off) != (ssize_t)end) { free(index); return NULL; }
    TreePack *p = &in->packs[in->n++];
    *p = (TreePack){file,file->off,file->size,end,entries,hashes,n,index};
    return p;
}

static uint8_t *tree_entry(TreePack *p, const char *path) {
    uint64_t hash = tree_hash((const uint8_t *)path,strlen(path),UINT64_C(0xcbf29ce484222645));
    for (unsigned i = 0; i < p->count; ++i)
        if (tree_u64(p->index+p->hashes+i*8) == hash) return p->index+p->entries+i*24;
    return NULL;
}

static bool tree_read(void *ctx, const char *pack, const char *path, const uint8_t **data, size_t *n) {
    uint64_t at, bytes, size;
    unsigned type = 0;
    if (pack) {
        TreePack *p = tree_pack(ctx,pack);
        uint8_t *e = p ? tree_entry(p,path) : NULL;
        if (!e) return false;
        type = tree_u32(e) >> 16;
        size = tree_u32(e+4);
        bytes = tree_u32(e+8);
        at = tree_u64(e+16);
        if (at < p->index_size || at > p->bytes || bytes > p->bytes-at) return false;
        at += p->off;
    } else {
        RomFile *f = tree_source_file(path);
        if (!f) return false;
        at = f->off;
        bytes = size = f->size;
    }
    if (!bytes || !size || bytes > (64u<<20) || size > (64u<<20)) return false;
    uint8_t *buf = malloc(bytes);
    if (!buf || base_pread(buf,bytes,at) != (ssize_t)bytes) { free(buf); return false; }
    if (bytes != size) {
        uint8_t *dst = malloc(size);
        bool ok = dst && modloader_unpack(type,buf,bytes,dst,size);
        free(buf);
        if (!ok) { free(dst); return false; }
        buf = dst;
    }
    *data = buf;
    *n = size;
    return true;
}

static void tree_release(void *ctx, const uint8_t *p) { free((void *)p); }


static bool tree_merge(TreeArchive *a, TreePack *p) {
    size_t size = 0, added = 0;
    for (size_t j = 0; j < a->field.count; ++j) {
        const RemasterTreeMember *m = &a->field.members[j];
        uint8_t *e = tree_entry(p,m->path);
        if (!e || !m->data || m->size > 84 + CVM_MAX_WORLD*64) return false;
        size_t old = tree_u32(e+4);
        if (old == m->size) continue;
        if (old > m->size || (m->size-old)%64) return false;
        size += (m->size+15) & ~(size_t)15;
        added += (m->size-old)/64;
    }
    if (added != a->field.added || size > (8u<<20)) return false;
    if (!size) return true;
    a->tail = calloc(size,1);
    if (!a->tail) return false;
    for (size_t j = 0; j < a->field.count; ++j) {
        const RemasterTreeMember *m = &a->field.members[j];
        uint8_t *e = tree_entry(p,m->path);
        if (tree_u32(e+4) == m->size) continue;
        uint64_t off = p->bytes + a->size;
        uint32_t entry[] = {0,(uint32_t)m->size,(uint32_t)m->size};
        memcpy(e,entry,sizeof entry);
        memcpy(e+16,&off,8);
        memcpy(a->tail+a->size,m->data,m->size);
        a->size += (m->size+15) & ~(size_t)15;
    }
    return a->size == size;
}

static ssize_t tree_range(int area, uint64_t off, uint8_t *out, uint64_t n) {
    if (area < 0 || area > TREE_RESIDENT) return -1;
    TreeArchive *a = &tree_archives[area];
    TreePack *p = &a->terrain;
    uint64_t full = p->bytes+a->size;
    if (off > full || n > full-off) return -1;
    uint64_t done = 0;
    if (off < p->index_size) {
        // The game opens the field's pack at the start of a loading screen: time to grow its trees.
        remaster_variety_want_area(area);
        done = n < p->index_size-off ? n : p->index_size-off;
        memcpy(out,p->index+off,done);
    }
    if (done < n && off+done < p->bytes) {
        uint64_t count = n-done < p->bytes-(off+done) ? n-done : p->bytes-(off+done);
        if (base_pread(out+done,count,p->off+off+done) != (ssize_t)count) return -1;
        done += count;
    }
    if (done < n) memcpy(out+done,a->tail+(off+done-p->bytes),n-done);
    return (ssize_t)n;
}

static void tree_close(TreeArchive *a) {
    free(a->terrain.index);
    free(a->tail);
    remaster_tree_free(&a->field);
    *a = (TreeArchive){0};
}
static int tree_published = -1;
RT_ON_RESET(tree_reset) {
    tree_published = -1;
    remaster_tree_clear();
    remaster_variety_clear();
    for (int i = 0; i < 7; ++i) tree_close(&tree_archives[i]);
}

void remaster_tree_select(int id) {
    int area = id == 6 ? 0 : id >= 1 && id <= 5 ? id : -1;
    if (area == tree_published) return;
    tree_published = area;
    if (area < 0 || !tree_archives[area].field.count) {
        remaster_tree_clear();
        return;
    }
    const RemasterTreeField *f = &tree_archives[area].field;
    if (!remaster_tree_load(f->members,f->count,f->heights,f->reject)) {
        remaster_tree_clear();
        return;
    }
    remaster_debris_select(area);
}

// Append one generated placement table. Keep the original pack offsets,
// paths, lookup tables and all unrelated bytes. Capacity is bounded per area.
static bool tree_props(TreeArchive *resident, int area, const RemasterTreeField *field) {
    if (!field->props_size) return !field->props;
    if (!field->props || !resident->terrain.file || !area || area > 5 ||
        field->props_size < 8 || field->props_size > (2u << 20)) return false;
    char path[96];
    snprintf(path,sizeof path,"bin/field/param/placement/ha_area%02d/bg_parts/bg_parts.bin",area);
    uint8_t *entry = tree_entry(&resident->terrain,path);
    if (!entry || tree_u32(entry+4) >= field->props_size) return false;
    size_t bytes = (field->props_size + 15) & ~(size_t)15;
    uint8_t *tail = realloc(resident->tail,resident->size + bytes);
    if (!tail) return false;
    resident->tail = tail;
    memcpy(tail+resident->size,field->props,field->props_size);
    memset(tail+resident->size+field->props_size,0,bytes-field->props_size);
    uint64_t offset = resident->terrain.bytes + resident->size;
    // An uncompressed entry needs both level and type zero. Leaving
    // the old level invalidates the entire area's placement table.
    uint32_t plain[] = {0,(uint32_t)field->props_size,(uint32_t)field->props_size};
    memcpy(entry,plain,sizeof plain);
    memcpy(entry+16,&offset,8);
    resident->size += bytes;
    return true;
}


// The seeded trees can be wider or taller than the model they replace. Widen the culling boxes of
// those models, so the game does not drop a tree whose crown is still in view.
static bool tree_bounds(TreeArchive *a, TreeInputs *in, TreePack *p, const char *pack, int area) {
    FILE *f = remaster_tree_bounds_file();
    if (!f) return true;
    int count=0, boxes=0;
    const uint8_t *src=NULL;
    char line[2048],model[80],file[96],path[256];
    size_t length, expected;
    while (fgets(line,sizeof line,f)) {
        int i,n,used;
        float lo[3], hi[3], sphere[4];
        if (line[0]!='B') continue;
        if (sscanf(line,"B %d %79s %95s %zu %d %f %f %f %f %f %f %f %f %f %f %n",&i,model,file,&expected,&n,
            lo,lo+1,lo+2,hi,hi+1,hi+2,sphere,sphere+1,sphere+2,sphere+3,&used)!=15) goto bad;
        if (area!=i) continue;
        if (n<1 || n>32 || !strstr(file,".trm") || strncmp(file,"plants_",7) || strstr(file,"..") ||
            strpbrk(file,"/\\") || !(sphere[3]>0 && sphere[3]<128)) goto bad;
        snprintf(path,sizeof path,"bin/field/terrain/ha_area%02d/terrain/%s",area,file);
        uint8_t *e=tree_entry(p,path);
        if (!e || !tree_read(in,pack,path,&src,&length) || length!=expected || length<32 || length>65536) goto bad;
        size_t bytes=(length+15)&~(size_t)15;
        if (a->size+bytes>8u<<20) goto bad;
        uint8_t *tail=realloc(a->tail,a->size+bytes);
        if(!tail) goto bad;
        a->tail=tail;
        uint8_t *w=tail+a->size;
        memset(w,0,bytes);
        memcpy(w,src,length);
        free((void *)src);
        src=NULL;
        const char *q=line+used;
        for(int j=0;j<n;++j) {
            unsigned x,y,z;
            if(sscanf(q,"%u %u %u %n",&x,&y,&z,&used)!=3 || x>length-12 || y>length-12 || z>length-16 ||
               x<4 || y<4 || z<4) goto bad;
            q+=used;
            memcpy(w+x,lo,12); memcpy(w+y,hi,12); memcpy(w+z,sphere,16);
            ++boxes;
        }
        uint64_t offset=p->bytes+a->size;
        uint32_t entry[]={0,(uint32_t)length,(uint32_t)length};
        memcpy(e,entry,12); memcpy(e+16,&offset,8);
        a->size+=bytes;
        ++count;
    }
    fclose(f);
    LOG("[trees] area %d: %d files with wider boxes (%d), %zu bytes\n",area,count,boxes,a->size);
    return true;
bad:
    free((void *)src);
    fclose(f);
    LOG("[trees] area %d: wider boxes rejected at %d\n",area,count);
    return false;
}

static void tree_mount(const uint8_t *fmeta, uint64_t foff, uint64_t fsz) {
    // Version fingerprints cover the member tables and offsets. Do not
    // assume a packed member keeps its layout after a mod or game update.
    static const uint64_t fingerprint[6] = {
        0x12502ff92c781cd2ull,0x76294129a750ec25ull,0x9b05ee0e1d78165eull,
        0xbe7538de5d7f2761ull,0x83cfd9bda5852553ull,0x960dca7b0919470bull
    };
    bool trees_on = settings_remaster_trees();
    remaster_variety_enable(trees_on);
    int percent = trees_on ? remaster_tree_density() : 100;
    int scenery = trees_on ? remaster_debris_amount() : 0;
    const char *shared = "bin/archive/field/resident_release.gfpak";
    TreeInputs input = {0};
    TreeArchive *resident = &tree_archives[TREE_RESIDENT];
    TreePack *base = tree_pack(&input,shared);
    if (!base || (base->bytes & 15) || tree_hash(base->index,base->index_size,UINT64_C(14695981039346656037)) !=
                 UINT64_C(0xfc91c914b5015669)) {
        if (base) free(base->index);
        LOG("[remaster] resident placements modified or unsupported, keeping original scenery\n");
        return;
    }
    resident->terrain = *base;
    for (int area = 0; area < 6; ++area) {
        TreeInputs in = {0};
        RemasterTreeFiles files = {&in,tree_read,tree_release};
        TreeArchive *a = &tree_archives[area];
        char name[96];
        snprintf(name,sizeof name,"bin/archive/field/terrain/ha_area%02d.gfpak",area);
        TreePack *p = tree_pack(&in,name);
        if (p && tree_hash(p->index,p->index_size,UINT64_C(14695981039346656037)) == fingerprint[area] &&
            remaster_tree_generate(&files,area,percent,scenery,&a->field) &&
            tree_merge(a,p) && tree_bounds(a,&in,p,name,area) && tree_props(resident,area,&a->field)) {
            if (a->size) {
                replace_rom_file((int)(p->file-rom_files),name,p->bytes+a->size,-1-area,fmeta,foff,fsz);
                a->terrain = *p;
                p->index = NULL;
            }
            remaster_variety_places(area,&a->field);
            LOG("[remaster] area %d trees %zu original + %zu of %zu available\n",
                area,a->field.original,a->field.added,a->field.available);
        } else {
            tree_close(a);
            LOG("[remaster] area %d unavailable, modified or unsupported, keeping original placement\n",area);
        }
        for (size_t i = 0; i < in.n; ++i) free(in.packs[i].index);
    }
    if (resident->size) {
        LOG("[remaster] scenery resident overlay %zu bytes\n",resident->size);
        replace_rom_file((int)(base->file-rom_files),shared,base->bytes+resident->size,
                         -1-TREE_RESIDENT,fmeta,foff,fsz);
    } else tree_close(resident);
}

