#include "remaster_tree_density.h"
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum { SIDE = 1025, CELLS = SIDE - 1, LIMIT = 8192 };
typedef struct {
    size_t n;
    RemasterTreeSource *trees;
    float *ground;
    uint8_t *reject;
} Field;

static Field field;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void replace(Field next) {
    pthread_mutex_lock(&lock);
    Field old = field;
    field = next;
    pthread_mutex_unlock(&lock);
    free(old.trees);
    free(old.ground);
    free(old.reject);
}

void remaster_tree_clear(void) { replace((Field){0}); remaster_debris_clear(); }

bool remaster_tree_publish(const RemasterTreeSource *trees, size_t n,
                           const float *ground, const uint8_t *reject) {
    Field next = { .n = n };
    if ((n && !trees) || n > LIMIT || (reject && !ground)) goto fail;
    if (n) {
        next.trees = malloc(n * sizeof(*trees));
        if (!next.trees) goto fail;
        for (size_t i = 0; i < n; ++i) {
            const RemasterTreeSource *src = &trees[i];
            if (!src->model[0] || !memchr(src->model, 0, sizeof src->model) ||
                strpbrk(src->model, "/\\.") || src->world[15] != 1) goto fail;
            for (int j = 0; j < 16; ++j)
                if (!isfinite(src->world[j])) goto fail;
        }
        memcpy(next.trees, trees, n * sizeof(*trees));
    }
    if (ground) {
        const size_t size = SIDE * SIDE * sizeof(float);
        next.ground = malloc(size);
        if (!next.ground) goto fail;
        for (int i = 0; i < SIDE*SIDE; ++i)
            if (!isfinite(ground[i]) || fabsf(ground[i]) > 10000.f) goto fail;
        memcpy(next.ground, ground, size);
        if (reject) {
            next.reject = malloc(CELLS * CELLS);
            if (!next.reject) goto fail;
            memcpy(next.reject, reject, CELLS * CELLS);
        }
    }
    replace(next);
    return true;
fail:
    free(next.trees);
    free(next.ground);
    free(next.reject);
    remaster_tree_clear();
    return false;
}

static double distance2(const float eye[3], const RemasterTreeSource *src) {
    double x = (double)src->world[12] - eye[0], z = (double)src->world[14] - eye[2];
    return x*x + z*z;
}

size_t remaster_tree_nearby(const float eye[3], float radius, RemasterTreeSource *out, size_t cap) {
    if (!eye || !out || !cap || !isfinite(eye[0]) || !isfinite(eye[2]) ||
        !isfinite(radius) || radius < 0.f) return 0;
    size_t n = 0;
    pthread_mutex_lock(&lock);
    for (size_t i = 0; i < field.n; ++i) {
        const RemasterTreeSource *src = field.trees+i;
        double d = distance2(eye, src);
        if (d > (double)radius*radius) continue;
        size_t lo = 0, hi = n;
        while (lo < hi) {
            size_t j = (lo+hi)/2;
            double other = distance2(eye, out+j);
            if (other < d || (other == d && out[j].id < src->id)) lo = j+1;
            else hi = j;
        }
        if (lo == cap) continue;
        if (n < cap) ++n;
        if (n > lo+1) memmove(out+lo+1, out+lo, (n-lo-1)*sizeof(*out));
        out[lo] = *src;
    }
    pthread_mutex_unlock(&lock);
    return n;
}

bool remaster_tree_patch(int gx, int gz, unsigned side, float *pairs) {
    if (!side || side > SIDE || !pairs) return false;
    pthread_mutex_lock(&lock);
    bool ready = field.ground != NULL;
    for (unsigned j = 0; j < side; ++j) {
        for (unsigned i = 0; i < side; ++i) {
            int64_t x = (int64_t)gx+i, z = (int64_t)gz+j;
            bool inside = ready && x >= 0 && x < SIDE && z >= 0 && z < SIDE;
            *pairs++ = inside ? field.ground[z*SIDE+x] : 0.f;
            *pairs++ = !inside || !field.reject || x >= CELLS || z >= CELLS ||
                       field.reject[z*CELLS+x] ? 1.f : 0.f;
        }
    }
    pthread_mutex_unlock(&lock);
    return ready;
}

bool remaster_tree_ground(float x, float z, float *height, float normal[3]) {
    if (!height || !normal || !(x>=0 && x<=SIDE && z>=0 && z<=SIDE)) return false;
    const float step = (float)CELLS/SIDE;
    float u = x*step, v = z*step;
    int i = u >= CELLS ? CELLS-1 : (int)u, j = v >= CELLS ? CELLS-1 : (int)v;
    float a = u-i, b = v-j;
    pthread_mutex_lock(&lock);
    if (!field.reject || field.reject[j*CELLS+i]) {
        pthread_mutex_unlock(&lock);
        return false;
    }
    const float *cell = field.ground+j*SIDE+i;
    float p=cell[0], q=cell[1], r=cell[SIDE], s=cell[SIDE+1];
    pthread_mutex_unlock(&lock);
    float dx, dz;
    if (a+b <= 1.f) {
        dx=q-p;
        dz=r-p;
        *height=p+a*dx+b*dz;
    } else {
        dx=s-r;
        dz=s-q;
        *height=s-(1-a)*dx-(1-b)*dz;
    }
    float inv=1.f/sqrtf(1.f+step*step*(dx*dx+dz*dz));
    normal[0]=-dx*step*inv;
    normal[1]=inv;
    normal[2]=-dz*step*inv;
    return true;
}

size_t remaster_tree_prefix(int percent, size_t original, size_t available) {
    if (percent <= 100 || !original || original > LIMIT || available > LIMIT-original) return 0;
    uint64_t request = ((uint64_t)(percent-100)*original + 50)/100;
    return request < available ? (size_t)request : available;
}

static uint32_t word(const uint8_t *p) {
    uint32_t n;
    memcpy(&n, p, sizeof n);
    return n;
}

bool remaster_tree_load(const RemasterTreeMember *members, size_t count,
                        const float *ground, const uint8_t *reject) {
    RemasterTreeSource *trees = NULL;
    size_t total = 0;
    if ((count && !members) || count > LIMIT) goto fail;
    for (size_t i = 0; i < count; ++i) {
        const RemasterTreeMember *p = members+i;
        const uint8_t *b = p->data;
        if (!b || p->size < 148 || !p->path || !p->path[0] || !p->model ||
            strlen(p->model) >= sizeof trees->model) goto fail;
        uint32_t n = word(b+32);
        if (!n || n > CVM_MAX_WORLD || n > LIMIT-total || p->size != 84 + n*64 ||
            word(b) != 20 || word(b+24) != 36+n*64 || word(b+56) != n*64 ||
            word(b+60+n*64) != 17 || memcmp(b+64+n*64, "SrtInstanceBuffer", 18)) goto fail;
        total += n;
    }
    if (total && !(trees = calloc(total,sizeof(*trees)))) goto fail;
    size_t row = 0;
    for (size_t i = 0; i < count; ++i) {
        const RemasterTreeMember *p = members+i;
        const uint8_t *b = p->data;
        uint64_t key = UINT64_C(14695981039346656037);
        for (const unsigned char *s = (const unsigned char *)p->path; *s; ++s)
            key = (key ^ *s)*UINT64_C(1099511628211);
        for (uint32_t j = 0; j < word(b+32); ++j) {
            RemasterTreeSource *tree = &trees[row++];
            tree->id = (key ^ j)*UINT64_C(1099511628211);
            memcpy(tree->model, p->model, strlen(p->model)+1);
            memcpy(tree->world, b+60+j*64, 64);
            if (tree->world[3] || tree->world[7] || tree->world[11]) goto fail;
        }
    }
    bool ok = remaster_tree_publish(trees,total,ground,reject);
    free(trees);
    return ok;
fail:
    free(trees);
    remaster_tree_clear();
    return false;
}
