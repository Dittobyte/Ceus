// Leaf groups -> leaf cards. A group is a small flattened dome of cards. Many of them overlap
// along the branches and take most of their shading from the whole crown, so they read as one mass
// with a lit top and a dark inside.
#include "remaster_treegen_tree.h"
#include <string.h>

// Share of the cards each level draws, and their growth in exchange. From level 2 on every card
// shows the picture with the smallest leaves.
static const double KEEP[3] = {1, .44, .16}, GROW[3] = {1, 1.44, 2.15}, SHIFT[3] = {0, .12, .34};
static const double FOLD = .10;

// Where a point lies in the crown: -1 to 1 sideways and from foot to top.
static V3 in_crown(const Tree *t, V3 p) {
    const Crown *c = &t->crown;
    double mid = (c->lo + c->hi) / 2, half = (c->hi - c->lo) / 2;
    return v3((p.x - c->c.x) / c->wide, (p.y - mid) / half, (p.z - c->c.z) / c->wide);
}
// A card is a flat picture, and one that lies flat is a streak from the ground. Keep it upright
// enough: `most` limits how far it may face up or down.
static V3 upright(V3 m, double most) {
    if (absd(m.y) <= most) return m;
    double flat = sqrt(m.x * m.x + m.z * m.z);
    if (!(flat > 0)) flat = 1;
    double k = sqrt(1 - most * most) / flat;
    return v3(m.x * k, m.y > 0 ? most : -most, m.z * k);
}

static double cards_for(const Pad *a, double layers, double size) {
    double area = layers * TG_TAU * a->rx * (.45 * a->rx + .75 * a->ry) / .62;
    return maxd(5, roundi(area / (size * size)));
}
// How much the groups above darken point p.
static double shade_of(const Tree *t, const int *above, int n, V3 p) {
    double over = 0;
    for (int i = 0; i < n; i++) {
        const Pad *b = &t->pad[above[i]];
        double dx = p.x - b->c.x, dz = p.z - b->c.z, dy = b->c.y - p.y, q = (dx * dx + dz * dz) / (b->rx * b->rx);
        if (q < 1 && dy > 0 && dy < 5) over = maxd(over, (1 - q) * smoothd(0, b->ry, dy) * (1 - dy / 6));
    }
    return over;
}
// The order of cards in a group is a low-discrepancy walk, so any first part covers the whole
// dome. Distant levels draw the first part only.
CardPad *tg_cards(Tree *t, double spare) {
    const Recipe *R = t->R;
    Stream r = tg_stream(t->seed, 3);
    CardPad *list = tg_alloc(t->mem, t->npad * sizeof *list);
    int *above = tg_alloc(t->mem, t->npad * sizeof *above);
    double size = at_age(R->leaf, t->age), layers = at_age(R->cover, t->age), most = mind(R->most, spare);
    // A tree with much foliage gets larger cards instead of more of them.
    for (int i = 0; i < 40; i++) {
        double sum = 0;
        for (int k = 0; k < t->npad; k++) sum += cards_for(&t->pad[k], layers, size);
        if (!(sum > most)) break;
        size *= 1.06;
    }
    for (int i = 0; i < t->npad; i++) {
        const Pad *a = &t->pad[i];
        int n = (int)cards_for(a, layers, size), nabove = 0;
        // Only groups that reach over this one can shade it.
        for (int k = 0; k < t->npad; k++) {
            const Pad *b = &t->pad[k];
            V3 d = sub(b->c, a->c);
            double far = b->rx + 1.4 * a->rx;
            if (k != i && d.x * d.x + d.z * d.z < far * far && d.y > -1.1 * a->ry && d.y < 5 + 1.1 * a->ry) above[nabove++] = k;
        }
        double inset = roundi(clampd(26 * (2 * a->rx + a->ry) / 3, 8, 70)), phase = next(&r);
        list[i] = (CardPad){tg_alloc(t->mem, n * sizeof(Card)), n};
        for (int j = 0; j < n; j++) {
            // Height on the dome from -.45 (hanging rim) to 1 (top).
            double h = lerpd(-.45, 1, fmod(phase + j * .6180339887, 1));
            double phi = a->turn + j * TG_TAU * .7548776662 + spread(&r, .25), ring = sqrt(maxd(0, 1 - h * h));
            double wave = 1 + .13 * tg_sin(2 * phi + a->wave[0]) + .11 * tg_sin(3 * phi + a->wave[1]) + .07 * tg_sin(5 * phi + a->wave[2]);
            double deep = j % 5 == 4 ? .55 : range(&r, .80, 1.04), x = ring * tg_cos(phi), z = ring * tg_sin(phi);
            Card c = {.a = a, .inset = inset};
            V3 p = add(a->c, v3(a->rx * wave * deep * x, a->ry * deep * h, a->rx * wave * deep * z));
            c.own = mind(.9999, next(&r));
            c.spray = next(&r) < R->spray;
            c.s = size * range(&r, .80, 1.18);
            V3 e = in_crown(t, p), all = unit(v3(e.x, e.y * .6 + 1e-6, e.z));
            double fx = spread(&r, .9), fy = spread(&r, .7), fz = spread(&r, .9);
            V3 face = unit(add(add(v3(x * .8, h * .6, z * .8), mul(all, .5)), v3(fx, fy, fz)));
            V3 m = upright(face, face.y > 0 ? .66 : .74);
            // Leaves of a tuft point anywhere, those of a spray out and down.
            V3 down = across(mad(v3(0, -1, 0), v3(x, 0, z), .5), m);
            V3 dv = turn(down, m, c.spray ? spread(&r, 1.9) : next(&r) * TG_TAU);
            double value = (deep < .7 ? -.14 : 0) - .17 * shade_of(t, above, nabove, p);
            bool snow;
            if (R->layers) {
                // Needle fans grow outward along the bough and hang a little. Their roll differs,
                // so some face the eye from every side.
                double ox = spread(&r, .35), oy = a->dir.y + .30 * h - R->hang * next(&r), oz = spread(&r, .35);
                V3 out = unit(add(add(a->dir, mul(v3(x, 0, z), .8)), v3(ox, oy, oz)));
                c.du = turn(across(TG_UP, out), out, spread(&r, 1.15));
                c.dv = out;
                snow = next(&r) < R->snow * smoothd(-.25, .25, h);
                c.p = mad(p, TG_UP, snow ? .10 : 0);
                c.s *= 1.12;
                c.cell = 4;
                c.value = value + .06 * h + (snow ? .26 : .06);
                c.spray = true;
            } else {
                snow = next(&r) < R->snow * smoothd(.05, .45, h) * smoothd(-.5, .1, e.y);
                c.p = p;
                c.du = cross(dv, m);
                c.dv = dv;
                c.cell = c.spray ? 2 : c.own < .5 ? 0 : 1;
                c.value = value + (snow ? .2 : 0);
            }
            c.flip = next(&r) < .5;
            c.kind = snow ? 5 : R->leaf_kind;
            list[i].card[j] = c;
        }
    }
    return list;
}

// A card is folded along the diagonal its two triangles share. When one half is seen from the
// edge the other is not, so no card shrinks to a long streak.
typedef struct { V3 at[4]; } Quad;
static Quad quad(V3 c, V3 du, V3 dv, double w, double h, double fold) {
    static const int side[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    V3 back = mul(cross(du, dv), fold * (w + h));
    Quad q;
    for (int i = 0; i < 4; i++) {
        int a = side[i][0], b = side[i][1];
        q.at[i] = mad(mad(mad(c, du, w * a), dv, h * b), back, a * b > 0 ? -1 : 1);
    }
    return q;
}
// The space under walkable trees: 5 m high within 3 m of the trunk.
static bool blocked(const Tree *t, const Quad *q) {
    for (int i = 0; i < 4 && t->walk; i++)
        if (q->at[i].y < 5.02 && q->at[i].x * q->at[i].x + q->at[i].z * q->at[i].z < 9.8) return true;
    return false;
}
static void raise_to(Quad *q, double y) { for (int i = 0; i < 4; i++) q->at[i].y = maxd(q->at[i].y, y); }

// What the corners of one card share. extra holds centimetres of shadow inset plus a random
// fraction. The envelope (centre, rx, ry) gives the normals and the painted depth.
typedef struct { V3 mid, c; double rx, ry, value, extra, tip0, tip1; int cell, kind; bool flip; } Look;
static void card(const Tree *t, Out *out, const Quad *q, const Look *k) {
    uint32_t base = out->nv;
    for (int m = 0; m < 4; m++) {
        V3 p = q->at[m], d = sub(p, k->c);
        double s = m >> 1, e = ((m & 1) != (k->flip ? 1 : 0)) ? .988 : .012;
        // Normal and depth: a part from the group, the larger part from the whole crown. Dark
        // below and inside, light on top and outside.
        V3 own = unit(v3(d.x / (k->rx * k->rx), (d.y + k->ry * .30) / (k->ry * k->ry), d.z / (k->rx * k->rx)));
        V3 at = in_crown(t, p), all = unit(v3(at.x, at.y * .8 + .35, at.z));
        double outer = sqrt(dot(at, at));
        double depth = .56 + .17 * smoothd(-.8, .9, d.y / k->ry) + .25 * smoothd(-.9, .7, at.y) + .14 * smoothd(.35, .95, outer);
        V3 n = unit(add(mul(own, .42), mul(all, .58)));
        tg_vertex(out, (double[16]){p.x, p.y, p.z, k->mid.x, k->mid.y, k->mid.z,
                                    ((k->cell < 4 ? 3 : k->cell - 3) + e) / 3, ((k->cell < 3 ? k->cell : 3) + .012 + s * .976) / 3,
                                    m >> 1 ? k->tip1 : k->tip0, k->kind, n.x, n.y, n.z,
                                    clampd(depth + k->value, .36, 1.12), k->extra, 2});
    }
    static const int corner[6] = {0, 1, 2, 2, 1, 3};
    for (int i = 0; i < 6; i++) tg_index(out, 1, base + corner[i]);
}

// Levels 0 to 2 draw the same cards at the same places, fewer and larger ones with distance, so
// the outline and the shading stay where they are.
void tg_foliage(Tree *t, const CardPad *list, int level, Out *out) {
    bool layers = t->R->layers;
    for (int i = 0; i < t->npad; i++) {
        int n = (int)maxd(level < 2 ? 3 : 2, roundi(list[i].n * KEEP[level]));
        for (int j = 0; j < n && j < list[i].n; j++) {
            const Card *c = &list[i].card[j];
            const Pad *a = c->a;
            double s = mind(c->s * GROW[level] * (level > 1 && layers ? 1.1 : 1), a->rx * 2);
            V3 mid = add(c->p, mul(sub(a->c, c->p), SHIFT[level]));
            Quad q = quad(mid, c->du, c->dv, s * .5, s * .5, FOLD);
            if (blocked(t, &q)) continue;
            bool spray = c->spray && level < 2;
            card(t, out, &q, &(Look){mid, a->c, a->rx, a->ry, c->value, c->inset + c->own, spray ? 0 : .35, spray ? 1 : .35 + .4,
                                     level < 2 || layers ? c->cell : 3, c->kind, c->flip});
        }
    }
}
// The far level of the snow fir: `count` of its own needle cards, spread over all boughs and much
// larger. Clusters would lose its white tip.
void tg_far_boughs(Tree *t, const CardPad *list, int count, Out *out) {
    const Card **all = tg_alloc(t->mem, 40 * t->npad * sizeof *all);
    int total = 0;
    for (int i = 0; i < 40; i++)
        for (int k = 0; k < t->npad; k++) if (i < list[k].n) all[total++] = &list[k].card[i];
    int first = total < (count > t->npad ? count : t->npad) ? total : count > t->npad ? count : t->npad;
    int n = count < first ? count : first;
    double grow = sqrt((double)total / n) * .80;
    for (int j = 0; j < n; j++) {
        const Card *c = all[(int)floor((j + .5) * first / n)];
        const Pad *a = c->a;
        double s = mind(c->s * grow, a->rx * 3.4);
        V3 mid = add(c->p, mul(sub(a->c, c->p), .45));
        Quad q = quad(mid, c->du, c->dv, s * .5, s * .5, FOLD);
        raise_to(&q, .05);
        if (!blocked(t, &q))
            card(t, out, &q, &(Look){mid, a->c, a->rx, a->ry, c->value, .99, .55, .55, c->cell, c->kind, c->flip});
    }
}
// The far level of every other kind has no groups of its own. A few cards stand around each
// cluster, placed and turned like the ones above.
void tg_domes(Tree *t, ClusterSet set, int each, Out *out, double grow) {
    const Recipe *R = t->R;
    Stream r = tg_stream(t->seed, 4);
    for (int i = 0; i < set.n; i++) for (int j = 0; j < each; j++) {
        const Cluster *a = &set.at[i];
        double phi = TG_TAU * (j + spread(&r, .2)) / each + a->c.x, h = j % 2 ? .45 : -.15, x = tg_cos(phi), z = tg_sin(phi);
        V3 mid = add(a->c, v3(a->rx * .42 * x, a->ry * .7 * h, a->rx * .42 * z)), m = upright(unit(v3(x, h + .2, z)), .5);
        V3 dv = turn(across(TG_UP, m), m, spread(&r, .6)), du = cross(dv, m);
        Quad q = quad(mid, du, dv, a->rx * grow, mind(a->rx, a->ry * 1.25) * grow, FOLD);
        if (blocked(t, &q)) raise_to(&q, 5.05);
        bool snow = (h > 0 || R->layers) && next(&r) < R->snow * (R->layers ? .72 : 1.1);
        card(t, out, &q, &(Look){mid, a->c, a->rx, a->ry, 0, .99, .55, .55, R->layers ? 5 : 3, snow ? 5 : R->leaf_kind, j % 2});
    }
}

// Merge the nearest groups until counts[i] are left, largest count first. Each group remembers
// its best partner, so a merge only looks at the ones it touched.
typedef struct { double g; int j; } Best;
typedef struct { Cluster *at; bool *gone; Best *best; int n; } Merge;
static double cluster_gap(const Cluster *a, const Cluster *b) {
    V3 d = sub(a->c, b->c);
    return (d.x * d.x + 2.2 * d.y * d.y + d.z * d.z) * (a->w + b->w);
}
static void find_partner(Merge *m, int i) {
    m->best[i] = (Best){1e9, -1};
    for (int j = i + 1; j < m->n; j++) {
        if (m->gone[j]) continue;
        double g = cluster_gap(&m->at[i], &m->at[j]);
        if (g < m->best[i].g) m->best[i] = (Best){g, j};
    }
}
void tg_clusters(Tree *t, const int *counts, int n, ClusterSet *out) {
    Merge m = {tg_alloc(t->mem, t->npad * sizeof(Cluster)), tg_alloc(t->mem, t->npad * sizeof(bool)),
               tg_alloc(t->mem, t->npad * sizeof(Best)), t->npad};
    for (int i = 0; i < m.n; i++) {
        const Pad *a = &t->pad[i];
        m.at[i] = (Cluster){a->c, a->rx * a->rx, a->rx, a->ry};
    }
    for (int i = 0; i < m.n; i++) find_partner(&m, i);
    int left = m.n;
    for (int c = 0; c < n; c++) {
        while (left > counts[c]) {
            int x = -1;
            for (int i = 0; i < m.n; i++)
                if (!m.gone[i] && m.best[i].j >= 0 && (x < 0 || m.best[i].g < m.best[x].g)) x = i;
            if (x < 0) { t->bad = true; return; }
            int y = m.best[x].j;
            Cluster a = m.at[x], b = m.at[y];
            double w = a.w + b.w;
            V3 d = sub(a.c, b.c);
            double flat = sqrt(d.x * d.x + d.z * d.z);
            // Half the distance is added along the line only, so keep a part of it.
            m.at[x] = (Cluster){mix(a.c, b.c, b.w / w), w, maxd(maxd(a.rx, b.rx), (a.rx * a.w + b.rx * b.w) / w + flat * .36),
                                maxd(maxd(a.ry, b.ry), (a.ry * a.w + b.ry * b.w) / w + absd(d.y) * .46)};
            m.gone[y] = true;
            left--;
            find_partner(&m, x);
            for (int i = 0; i < m.n; i++) {
                if (m.gone[i] || i == x) continue;
                if (m.best[i].j == x || m.best[i].j == y) find_partner(&m, i);
                else if (i < x) {
                    double g = cluster_gap(&m.at[i], &m.at[x]);
                    if (g < m.best[i].g) m.best[i] = (Best){g, x};
                }
            }
        }
        out[c] = (ClusterSet){tg_alloc(t->mem, left * sizeof(Cluster)), 0};
        for (int i = 0; i < m.n; i++) if (!m.gone[i]) out[c].at[out[c].n++] = m.at[i];
    }
}

// Shadow: whole-pad pictures per cluster, one standing and one lying across the pad, which
// catches a high sun.
void tg_puffs(Tree *t, ClusterSet set, Out *out) {
    for (int i = 0; i < set.n; i++) for (int j = 0; j < 2; j++) {
        const Cluster *a = &set.at[i];
        bool lies = j == 1;
        double phi = i * 2.39996 + j * TG_PI;
        // Standing cards lean a little so they never vanish from above, and cover the dome only,
        // which has little below its middle.
        V3 du = {tg_cos(phi), 0, tg_sin(phi)};
        V3 dv = lies ? unit(v3(-tg_sin(phi), .30, tg_cos(phi))) : unit(v3(-tg_sin(phi) * .34, 1, tg_cos(phi) * .34));
        Quad q = quad(mad(a->c, TG_UP, a->ry * (lies ? .30 : .14)), du, dv, a->rx, lies ? a->rx : a->ry * 1.12, 0);
        if (blocked(t, &q)) raise_to(&q, 5.05);
        card(t, out, &q, &(Look){a->c, a->c, a->rx, a->ry, 0, .99, .55, .55, t->R->layers ? 5 : 3, t->R->leaf_kind, (i + j) % 2});
    }
}
