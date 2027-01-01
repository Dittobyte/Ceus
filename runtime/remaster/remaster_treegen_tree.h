// The tree under construction. Private to the remaster_treegen_*.c files.
#pragma once
#include "remaster_treegen.h"
#include "remaster_treegen_num.h"
#include <setjmp.h>

// A species is a table of numbers. Pairs run from a young tree to an old one and are read at the
// tree's age, 0 to 1. Lengths are metres, angles degrees.
typedef struct {
    uint32_t id;
    double ages[3];           // share of young, grown and old trees
    double height[2];         // top of the crown
    double trunk[2];          // trunk radius at chest height
    double taper;             // 2 keeps the wood area at each fork, higher gives thin limbs
    double lean[2], kink[2];  // lean of the trunk, bend at each of its knots
    double yield[2];          // how far the trunk turns away from a limb that leaves it
    double clear[2];          // height of the first limb
    double walk;              // age from which a 5 m high space under the crown is kept
    double limbs[2], steep[2];        // number of main limbs, their angle from vertical (low, high limb)
    double crown[2], shape[6];        // crown width, and its outline at `shapes` heights
    int shapes;
    double internode[2];              // distance between knots on a limb
    double limb_kink, limb_up, limb_wander;
    struct { int every, from; double angle[2], length; } side, sub;  // branches of the limbs, and of those
    double pad[2], flat, pad_spread;  // leaf pad radius, height over radius, spread of sizes
    double apart;                     // how close two pads may come (0 merge, 1 fully apart)
    double leaf[2], cover[2], spray, most;  // card size, layers of cards, share of sprays, most cards
    double bow[2], widen;             // slow bend of the whole tree, crown width as a factor
    double group_per, group_size, group_reach, group_bridge;  // leaf groups per pad and between pads
    double roots[2], root_reach[2], stubs[2], knots[2], bare[2];
    double snow;                      // share of the upper cards that are snow
    int leaf_kind, wood_kind, bark;   // palette kinds, and the U band of the bark
    double grain[2];
    bool layers;                      // conifer: rings of boughs instead of forking limbs
    bool wood_only, pole, stump;      // dead bare trees, weathered poles, broken stumps
    double gap[2], boughs[2], rise[2], sag[2], hang;
} Recipe;
extern const Recipe tg_recipes[TREEGEN_KINDS];

// All memory of one tree comes from one growing arena and is freed at once.
typedef struct { struct Chunk *head; jmp_buf failed; } Arena;
void *tg_alloc(Arena *a, size_t bytes);  // zeroed. Without memory it jumps back to treegen_make

typedef struct { double a, w, h, fade; } Flute;
typedef struct { double a, s, h, w, down, up; } Ridge;
typedef struct { double a, w, reach, bend, h; } Toe;
// A limb is a chain of straight pieces between knots.
typedef struct {
    int order, parent, knot, id, pad, n, cut, nkid, ngroup, nflute, nridge;
    int *kid, *group;
    V3 *p, *t, *u;        // points, direction and one side vector
    double *r, *s, *load; // radius, arc length, leaf area carried
    double first;         // length of the first straight piece
    Flute flute[7];
    Ridge *ridge;
    bool has_twigs, dead;
    double twig[6];
} Limb;
typedef struct { int limb; V3 foot, dir, c; double rx, ry, turn, wave[3], low; } Pad;
typedef struct { enum { STUB, KNOT, TWIG } kind; Limb *l; double s, a, size, length, rise, jag[2], bend[3]; } Extra;
typedef struct { V3 c; double wide, lo, hi; } Crown;
enum { TG_LIMBS = 2048, TG_PADS = 4096, TG_POINTS = 64 };
typedef struct {
    Arena *mem;
    const Recipe *R;
    uint32_t seed;
    double age, height, radius, clear, padR;
    bool walk, bad;       // bad: outgrew a limit, give this tree up
    int nlimb, nbig, npad, ntoe, nextra;
    Limb *limb;
    Pad *big, *pad;       // leaf pads of the skeleton, and the leaf groups that fill them
    Crown crown;
    Toe toe[8];
    Extra extra[32];
} Tree;

// Vertices and the two index lists (wood, leaves) of one level.
typedef struct {
    Arena *mem;
    bool bad;
    uint32_t nv, cv, nf[2], cf[2];
    float (*v)[16];
    uint32_t *f[2];
} Out;
uint32_t tg_vertex(Out *o, const double row[16]);
void tg_index(Out *o, int list, uint32_t i);

typedef struct {
    V3 p, du, dv;
    double s, value, inset, own;
    const Pad *a;
    int cell, kind;
    bool spray, flip;
} Card;
typedef struct { Card *card; int n; } CardPad;
typedef struct { V3 c; double w, rx, ry; } Cluster;
typedef struct { Cluster *at; int n; } ClusterSet;

static inline double at_age(const double pair[2], double age) { return lerpd(pair[0], pair[1], age); }
double tg_shape(const Recipe *R, double u);
Limb *tg_limb(Tree *t, int order, int parent, int knot);
void tg_grow(Tree *t, double age);
void tg_conifer(Tree *t, Stream *r, double H, double clear, double reach);
void tg_conifer_groups(Tree *t, Stream *r);
Pad *tg_group(Tree *t, Stream *r, Limb *l, V3 foot, V3 c, double rx, double ry, double low, V3 dir);

void tg_prepare_wood(Tree *t);
void tg_wood(Tree *t, int level, Out *out);

CardPad *tg_cards(Tree *t, double spare);
void tg_foliage(Tree *t, const CardPad *list, int level, Out *out);
void tg_far_boughs(Tree *t, const CardPad *list, int count, Out *out);
void tg_domes(Tree *t, ClusterSet set, int each, Out *out, double grow);
void tg_clusters(Tree *t, const int *counts, int n, ClusterSet *out);
void tg_puffs(Tree *t, ClusterSet set, Out *out);
