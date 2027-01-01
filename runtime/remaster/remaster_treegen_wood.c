// Skeleton -> wood surface.
// One tube per limb with a cross section that is never round: flutes that run along the limb, a
// ridge under every branch that leaves it, and root toes at the foot. A branch starts on the
// surface of its parent with a widened collar and takes over the parent's shading there, so no
// joint line shows.
#include "remaster_treegen_tree.h"
#include <stdlib.h>
#include <string.h>

static const int SIDES[4][5] = {{20, 9, 6, 4, 3}, {8, 5, 4, 3, 3}, {5, 3, 3, 3, 3}, {3, 3, 3, 3, 3}};
static const double THIN[4] = {0, .075, .11, 9};  // limbs thinner than this at the base are left out per level
enum { MAX_SIDES = 20, MAX_RINGS = 160 };

static int sides_for(int level, double r, bool trunk) {
    return SIDES[level][trunk ? 0 : r > .24 ? 1 : r > .11 ? 2 : r > .05 ? 3 : 4];
}
static double angle_gap(double a, double b) {
    double d = a - b;
    return d - TG_TAU * floor(d / TG_TAU + .5);
}
// Angle of direction d around limb l at point k. Bisection instead of atan2, which differs
// between C libraries.
static double azimuth_of(const Limb *l, int k, V3 d) {
    V3 u = l->u[k], v = cross(l->t[k], u);
    double x = dot(d, u), y = dot(d, v), lo = 0, hi = TG_PI, m = sqrt(x * x + y * y);
    if (!(m > 0)) m = 1;
    for (int i = 0; i < 30; i++) {
        double c = (lo + hi) / 2;
        if (tg_cos(c) > x / m) lo = c;
        else hi = c;
    }
    return y < 0 ? -lo : lo;
}

// Radius of the limb surface at arc length s and angle a around it.
static double surface(const Tree *t, const Limb *l, double s, double r, double a, double y, bool coarse) {
    if (coarse) return r * (l->order ? 1.05 : 1.12 + .5 * clampd(1 - y / 1.3, 0, 1));
    double h = -.075;
    for (int i = 0; i < l->nflute; i++) {
        const Flute *f = &l->flute[i];
        double d = angle_gap(a, f->a) / f->w;
        h += f->h * tg_exp(-d * d) * (.72 + .28 * tg_sin(s / f->fade + f->a));
    }
    for (int i = 0; i < l->nridge; i++) {
        const Ridge *q = &l->ridge[i];
        double g = (s - q->s) / (s < q->s ? q->down : q->up);
        double d = angle_gap(a, q->a) / (q->w * (1 + .35 * clampd(-g, 0, 1)));
        if (g * g < 9 && d * d < 9) h += q->h * tg_exp(-g * g * 1.4 - d * d);
    }
    if (l->order == 0 && y < 2.6) {
        double near = clampd(1 - y / 2.6, 0, 1), foot = clampd(1 - y / .98, 0, 1.45), toe = 0, flute = 0;
        for (int i = 0; i < t->ntoe; i++) {
            const Toe *e = &t->toe[i];
            double d = angle_gap(a, e->a + e->bend * foot * foot * .35) / (e->w * (1.55 - .62 * clampd(foot, 0, 1)));
            double b = tg_exp(-d * d);
            if (b * e->reach > toe) toe = b * e->reach;
            flute += e->h * b;
        }
        h += near * near * (flute * 1.5 + .02) + toe * tg_pow(foot, 3.1);
    }
    return r * (1 + h);
}

typedef struct { V3 p, t, u; double r; } Station;
// Position, axis and radius at arc length s.
static Station station(const Limb *l, double s) {
    int i = 0;
    while (i < l->n - 2 && s > l->s[i + 1]) i++;
    double t = clampd((s - l->s[i]) / (l->s[i + 1] - l->s[i]), 0, 1);
    int w = t < .5 ? i : i + 1;
    V3 axis = t < 1e-6 ? l->t[i] : t > 1 - 1e-6 ? l->t[i + 1] : unit(sub(l->p[i + 1], l->p[i]));
    return (Station){mix(l->p[i], l->p[i + 1], t), axis, across(l->u[w], axis), lerpd(l->r[i], l->r[i + 1], t)};
}
typedef struct { V3 p, d; double r; } SurfacePoint;
static SurfacePoint surface_point(const Tree *t, const Limb *l, double s, double a, double scale, bool coarse) {
    Station q = station(l, s);
    V3 v = cross(q.t, q.u), d = add(mul(q.u, tg_cos(a)), mul(v, tg_sin(a)));
    return (SurfacePoint){mad(q.p, d, surface(t, l, s, q.r, a, q.p.y, coarse) * scale), d, q.r};
}
// Is p inside the limb near arc length s0? normal: away from the limb's middle line.
static bool inside(const Tree *t, const Limb *l, double s0, V3 p, double shrink, V3 *normal) {
    double best = 1e9, at = 0, r = 0;
    int hit = -1;
    V3 centre = {0, 0, 0};
    for (int i = 0; i < l->n - 1; i++) {
        if (l->s[i + 1] < s0 - 3 || l->s[i] > s0 + 3) continue;
        V3 e = sub(l->p[i + 1], l->p[i]);
        double f = clampd(dot(sub(p, l->p[i]), e) / dot(e, e), 0, 1);
        V3 c = mad(l->p[i], e, f);
        double d = len(sub(p, c));
        if (d < best) { best = d; hit = i; at = f; centre = c; r = lerpd(l->r[i], l->r[i + 1], f); }
    }
    *normal = TG_UP;
    if (hit < 0 || best < 1e-6) return true;
    *normal = mul(sub(p, centre), 1 / best);
    double a = azimuth_of(l, at < .5 ? hit : hit + 1, *normal), s = lerpd(l->s[hit], l->s[hit + 1], at);
    return best < surface(t, l, s, r, a, centre.y, false) * shrink;
}

// Everything random about the surface is decided here, once for all levels.
static void prepare_limb(Tree *t, Stream *r, Limb *l) {
    int n = l->n;
    V3 zero = {0, 0, 0};
    l->s = tg_alloc(t->mem, n * sizeof(double));
    l->t = tg_alloc(t->mem, n * sizeof(V3));
    l->u = tg_alloc(t->mem, n * sizeof(V3));
    for (int i = 1; i < n; i++) l->s[i] = l->s[i - 1] + len(sub(l->p[i], l->p[i - 1]));
    for (int i = 0; i < n; i++)
        l->t[i] = unit(add(i ? unit(sub(l->p[i], l->p[i - 1])) : zero, i < n - 1 ? unit(sub(l->p[i + 1], l->p[i])) : zero));
    if (!l->order) l->t[0] = l->t[1] = TG_UP;
    // Carry one side vector along the limb without any twist.
    l->u[0] = across(l->order ? TG_UP : v3(1, 0, 0), l->t[0]);
    for (int i = 1; i < n; i++) l->u[i] = across(l->u[i - 1], l->t[i]);
    l->nflute = l->order ? 3 : roundi(lerpd(4, 7, t->age));
    double phase = next(r) * TG_TAU, count = l->nflute;
    for (int i = 0; i < l->nflute; i++) {
        Flute *f = &l->flute[i];
        f->a = phase + TG_TAU * (i + spread(r, .24)) / count;
        f->w = (l->order ? 1 : 5 / count * .78) * range(r, .34, .62);
        f->h = range(r, .10, .22) * (l->order ? .9 : 1);
        next(r);  // (unused, keeps the sequence of the approved trees)
        f->fade = range(r, 2.5, 7);
    }
    l->ridge = tg_alloc(t->mem, l->nkid * sizeof(Ridge));
    l->has_twigs = !t->R->layers && !t->R->wood_only && l->pad >= 0 && t->big[l->pad].rx > 0;
    if (l->has_twigs) for (int i = 0; i < 6; i++) l->twig[i] = next(r);
}

// On the trunk, stubs and knots keep at least its own width from each other and from the limbs,
// measured along the trunk, so no two share a height.
enum { MAX_TAKEN = 256 };  // (a conifer trunk carries up to a hundred boughs)
typedef struct { double at[MAX_TAKEN]; int n; double clear_to; } Taken;
static double free_height(const Limb *trunk, Stream *r, Taken *used, double lo, double hi) {
    for (int i = 0; i < 8; i++) {
        double s = .55 + used->clear_to * range(r, lo, hi), gap = 2.3 * station(trunk, s).r + .25;
        bool ok = used->n < MAX_TAKEN;
        for (int j = 0; j < used->n && ok; j++) ok = absd(used->at[j] - s) > gap;
        if (ok) { used->at[used->n++] = s; return s; }
    }
    return 0;
}
static int pick(const Tree *t, Stream *r, const double pair[2]) {
    int n = roundi(at_age(pair, t->age) + spread(r, .6));
    return n > 0 ? n : 0;
}
static void put_extra(Tree *t, Extra e) {
    if (t->nextra < (int)(sizeof t->extra / sizeof *t->extra)) t->extra[t->nextra++] = e;
}
// Broken stubs, healed knots and bare twigs.
static void prepare_extras(Tree *t, Stream *r, Taken *used) {
    const Recipe *R = t->R;
    Limb *trunk = &t->limb[0];
    for (int i = pick(t, r, R->stubs); i > 0; i--) {
        int big = 0;
        for (int j = 0; j < t->nlimb; j++) big += t->limb[j].order == 1 && t->limb[j].r[0] > .06;
        Limb *l = trunk;
        if (i % 2 && big) {
            int want = (int)floor(next(r) * big);
            for (int j = 0; j < t->nlimb; j++)
                if (t->limb[j].order == 1 && t->limb[j].r[0] > .06 && want-- == 0) { l = &t->limb[j]; break; }
        }
        double s = l->order ? l->s[l->n - 1] * range(r, .25, .6) : free_height(trunk, r, used, .45, 1.5);
        double h = next(r), a = next(r) * TG_TAU;
        if (!l->order && s < 2.9) continue;
        Extra e = {.kind = STUB, .l = l, .s = s, .a = a};
        e.size = range(r, .22, .42);
        e.length = range(r, 1.6, 4.4);
        e.rise = range(r, .2, .9);
        e.jag[0] = h * TG_TAU;
        e.jag[1] = next(r) * TG_TAU;
        put_extra(t, e);
    }
    for (int i = pick(t, r, R->knots); i > 0; i--) {
        Extra e = {.kind = KNOT, .l = trunk, .s = free_height(trunk, r, used, .15, .95), .rise = .1};
        if (!(e.s > 0)) continue;
        e.a = next(r) * TG_TAU;
        e.size = range(r, .20, .34);
        e.jag[0] = next(r) * TG_TAU;
        put_extra(t, e);
    }
    for (int i = pick(t, r, R->bare); i > 0; i--) {
        Extra e = {.kind = TWIG, .l = trunk, .s = free_height(trunk, r, used, .5, 1.1)};
        if (e.s < 3.2) continue;
        e.a = next(r) * TG_TAU;
        e.size = range(r, .10, .17);
        e.length = range(r, .9, 2.1);
        e.rise = range(r, .1, .8);
        e.bend[0] = spread(r, 1);
        e.bend[1] = spread(r, 1);
        e.bend[2] = next(r);
        put_extra(t, e);
    }
}
void tg_prepare_wood(Tree *t) {
    const Recipe *R = t->R;
    Stream r = tg_stream(t->seed, 2);
    for (int i = 0; i < t->nlimb; i++) if (!t->limb[i].dead) prepare_limb(t, &r, &t->limb[i]);
    // A branch is held by a ridge that runs down the parent below it.
    for (int i = 1; i < t->nlimb; i++) {
        Limb *l = &t->limb[i];
        if (l->dead) continue;
        Limb *q = &t->limb[l->parent];
        int k = l->knot;
        double a = azimuth_of(q, k, unit(sub(l->p[1], l->p[0]))), share = clampd(l->r[0] / q->r[k], .15, 1);
        q->ridge[q->nridge++] = (Ridge){.a = a, .s = q->s[k] + q->r[k] * .5, .h = .12 + .30 * share, .w = .30 + .42 * share,
                                        .down = q->r[k] * (3 + 6 * share), .up = q->r[k] * 1.1};
    }
    Limb *trunk = &t->limb[0];
    Taken used = {.clear_to = trunk->nkid ? trunk->s[t->limb[trunk->kid[0]].knot] : 3};
    int toes = roundi(at_age(R->roots, t->age) + spread(&r, .4));
    t->ntoe = toes < 1 ? 1 : toes > 8 ? 8 : toes;
    double start = trunk->nridge ? trunk->ridge[0].a : next(&r) * TG_TAU;
    for (int i = 0; i < t->ntoe; i++) {
        Toe *e = &t->toe[i];
        e->a = start + TG_TAU * (i + (i ? spread(&r, .26) : 0)) / toes;
        e->w = range(&r, .20, .34) * 6 / toes;
        e->reach = range(&r, R->root_reach[0], R->root_reach[1]) * (i ? 1 : 1.15);
        e->bend = spread(&r, .30);
        e->h = range(&r, .10, .20);
    }
    for (int i = 0; i < trunk->nkid && used.n < MAX_TAKEN; i++) used.at[used.n++] = trunk->s[t->limb[trunk->kid[i]].knot];
    prepare_extras(t, &r, &used);
}

// Rings of points -> mesh with smooth normals across the seam.
typedef struct { V3 p[MAX_SIDES], n[MAX_SIDES]; bool has_n; double blend, v; } Ring;
typedef struct { Ring *ring; int n; } Rings;
typedef struct { double u, wide; int kind; } Skin;
static Ring *new_ring(Tree *t, Rings *rs, double v) {
    if (rs->n == MAX_RINGS) { t->bad = true; return &rs->ring[MAX_RINGS - 1]; }
    Ring *r = &rs->ring[rs->n++];
    r->has_n = false;
    r->v = v;
    return r;
}
static void mesh(Tree *t, Out *out, const Rings *rs, int M, Skin skin) {
    int N = rs->n;
    uint32_t base = out->nv;
    V3 *n = tg_alloc(t->mem, N * (M + 1) * sizeof(V3));
    for (int i = 0; i < N * (M + 1); i++) n[i] = v3(0, 0, 0);
    for (int i = 0; i + 1 < N; i++) for (int j = 0; j < M; j++) for (int half = 0; half < 2; half++) {
        const int at[2][3][2] = {{{i, j}, {i, j + 1}, {i + 1, j}}, {{i, j + 1}, {i + 1, j + 1}, {i + 1, j}}};
        V3 p[3];
        for (int k = 0; k < 3; k++) p[k] = rs->ring[at[half][k][0]].p[at[half][k][1] % M];
        V3 f = cross(sub(p[1], p[0]), sub(p[2], p[0]));
        if (dot(f, f) < 1e-16) continue;
        for (int k = 0; k < 3; k++) {
            V3 *sum = &n[at[half][k][0] * (M + 1) + at[half][k][1] % M];
            *sum = add(*sum, f);
            tg_index(out, 0, base + at[half][k][0] * (M + 1) + at[half][k][1]);
        }
    }
    for (int i = 0; i < N; i++) for (int j = 0; j <= M; j++) {
        const Ring *r = &rs->ring[i];
        V3 m = unit(n[i * (M + 1) + j % M]), p = r->p[j % M];
        if (r->has_n) m = unit(mix(m, r->n[j % M], r->blend));
        // The paint runs half way round and back, without a seam.
        double u = skin.u + skin.wide * (1 - absd(2. * j / M - 1));
        tg_vertex(out, (double[16]){p.x, p.y, p.z, 0, 0, 0, u, r->v, 0, skin.kind, m.x, m.y, m.z, 0, 0, 0});
    }
}

// First rings of a branch: on the parent's skin, wide, then settling. Returns where the rest starts.
static double collar(Tree *t, const Limb *l, int M, int level, Rings *rings) {
    const Limb *q = &t->limb[l->parent];
    double s0 = q->s[l->knot], R = q->r[l->knot], r = l->r[0];
    V3 d = unit(sub(l->p[1], l->p[0])), v = cross(d, l->u[0]), n;
    double reach = mind(l->first * .8, R * 3.2 + r), far[MAX_SIDES], out = 0;
    Ring *skin = new_ring(t, rings, 1);
    skin->has_n = true;
    skin->blend = .8;
    for (int j = 0; j < M; j++) {
        double a = TG_TAU * j / M;
        V3 o = add(mul(l->u[0], tg_cos(a)), mul(v, tg_sin(a)));
        // Wider below and above than at the sides, like a real branch collar.
        double along = absd(dot(o, q->t[l->knot])), below = maxd(0, -dot(o, q->t[l->knot]));
        double w = mind(r * (1.22 + .45 * along + .45 * below), R * .84 + (along + below) * r * .4);
        V3 from = mad(l->p[0], o, w);
        double lo = 0, hi = reach;
        if (!inside(t, q, s0, from, .92, &n)) hi = 0;
        else for (int i = 0; i < 13; i++) {
            double m = (lo + hi) / 2;
            if (inside(t, q, s0, mad(from, d, m), .92, &n)) lo = m;
            else hi = m;
        }
        skin->p[j] = mad(from, d, hi);
        far[j] = hi;
        inside(t, q, s0, skin->p[j], 1, &skin->n[j]);
    }
    for (int j = 0; j < M; j++) out = maxd(out, far[j]);
    if (level > 0 || r < .045) return out * .8;
    // The second ring follows the first at a distance and evens out.
    double settle = mind(out + r * 1.1, reach * 1.15);
    Ring *ring = new_ring(t, rings, 1 + out);
    ring->has_n = true;
    ring->blend = .28;
    memcpy(ring->n, skin->n, sizeof ring->n);
    for (int j = 0; j < M; j++) {
        double a = TG_TAU * j / M, s = lerpd(far[j], settle, .55);
        V3 o = add(mul(l->u[0], tg_cos(a)), mul(v, tg_sin(a)));
        ring->p[j] = mad(mad(l->p[0], d, s), o, r * 1.16);
    }
    return settle * .9;
}

static void strand(Tree *t, Out *out, Rings *rings, const V3 *path, const double *rs, int n, int M, int kind, int band) {
    V3 u = across(v3(.3, 1, .2), unit(sub(path[1], path[0])));
    double v0 = 1;
    rings->n = 0;
    for (int i = 0; i < n; i++) {
        V3 dir = unit(sub(path[i + 1 < n ? i + 1 : n - 1], path[i ? i - 1 : 0]));
        u = across(u, dir);
        V3 w = cross(dir, u);
        if (i) v0 += len(sub(path[i], path[i - 1]));
        Ring *ring = new_ring(t, rings, v0);
        for (int j = 0; j < M; j++)
            ring->p[j] = add(path[i], add(mul(u, rs[i] * tg_cos(TG_TAU * j / M)), mul(w, rs[i] * tg_sin(TG_TAU * j / M))));
    }
    mesh(t, out, rings, M, (Skin){band + 3, TG_PI * rs[0], kind});
}
// Thin twigs fan out inside the limb's own leaf groups. They show against the sky from below
// and carry the eye from the branch into the leaves without ever poking outside the foliage.
static void twigs(Tree *t, const Limb *l, Out *out, Rings *rings, int kind, int band) {
    if (!l->ngroup) return;
    int n = l->n;
    V3 root = l->p[n - 1 - l->cut], end = l->p[n - 1];
    int want = l->ngroup < 2 ? l->ngroup : 2;
    for (int i = 0; i < want; i++) {
        int gi = l->group[(int)floor(l->twig[i] * l->ngroup) % l->ngroup];
        const Pad *g = &t->pad[gi];
        if (t->walk && g->c.y < 5.05 && g->c.x * g->c.x + g->c.z * g->c.z < 9.8) continue;
        double f = .35 + .45 * l->twig[i + 2];
        double r = lerpd(l->r[n - 1 - l->cut], l->r[n - 1], f) * .68;
        V3 p0 = mix(root, end, f);
        V3 p2 = mix(p0, g->c, .94);
        strand(t, out, rings, (V3[]){p0, p2}, (double[]){r, 0}, 2, 3, kind, band);
    }
}

static Ring *torn_ring(Tree *t, Rings *rings, const Extra *e, V3 at, V3 d, V3 u, V3 v, double h, double w, double jag, double vv) {
    enum { M = 9 };
    Ring *r = new_ring(t, rings, vv);
    for (int j = 0; j < M; j++) {
        double a = TG_TAU * j / M, s = 1 + .13 * tg_sin(3 * a + e->jag[0]);
        double up = h + jag * (.55 * tg_sin(2 * a + e->jag[1]) + .45 * tg_sin(5 * a + e->jag[0]));
        r->p[j] = add(mad(at, d, up), add(mul(u, w * s * tg_cos(a)), mul(v, w * s * tg_sin(a))));
    }
    return r;
}
static void extra(Tree *t, const Extra *e, Out *out, Rings *rings, int kind, int band) {
    enum { M = 9 };
    SurfacePoint c = surface_point(t, e->l, e->s, e->a, .93, false);
    double r = e->size * c.r;
    if (r < .012) return;
    V3 d = unit(add(c.d, mul(TG_UP, e->kind == KNOT ? -.05 : e->rise)));
    if (e->kind == TWIG) {
        V3 b = unit(add(d, v3(e->bend[0] * .45, .35, e->bend[1] * .45)));
        V3 p1 = mad(c.p, d, e->length * .45), p2 = mad(p1, b, e->length * .55);
        strand(t, out, rings, (V3[]){mad(c.p, c.d, -r), p1, p2}, (double[]){r, r * .6, 0}, 3, 4, kind, band);
        V3 b2 = unit(add(d, v3(-e->bend[1] * .7, .1, e->bend[0] * .7)));
        strand(t, out, rings, (V3[]){p1, mad(p1, b2, e->length * (.25 + .25 * e->bend[2]))}, (double[]){r * .5, 0}, 2, 3, kind, band);
        return;
    }
    V3 u = across(e->l->order ? v3(0, 1, .1) : v3(.1, 1, 0), d), v = cross(d, u), sink;
    Ring *edge;
    rings->n = 0;
#define RING(h, w, jag, vv) torn_ring(t, rings, e, c.p, d, u, v, h, w, jag, vv)
    if (e->kind == STUB) {
        double L = e->length * r;
        RING(-.25 * r, 1.75 * r, 0, 1);
        RING(.55 * r, 1.14 * r, 0, 1 + .5 * r);
        RING(.55 * L + .3 * r, .90 * r, 0, 1 + .6 * L);
        edge = RING(L + .3 * r, .74 * r, .42 * r, 1 + L);
        sink = mad(c.p, d, L - .25 * r);
    } else {
        RING(-.10 * r, 2.1 * r, 0, 1);
        RING(.42 * r, 1.35 * r, 0, 1 + .7 * r);
        RING(.52 * r, .98 * r, 0, 1 + r);
        edge = RING(.30 * r, .66 * r, 0, 1 + 1.3 * r);
        sink = mad(c.p, d, .10 * r);
    }
#undef RING
    Ring *foot = &rings->ring[0];
    foot->has_n = true;
    foot->blend = .7;
    for (int j = 0; j < M; j++) foot->n[j] = c.d;
    mesh(t, out, rings, M, (Skin){band + 3, TG_PI * r, kind});
    // Torn face. U is the radius and V below -4 selects the broken-wood paint. A healed knot is
    // closed with bark.
    uint32_t k = out->nv;
    V3 n = unit(mad(d, TG_UP, .1));
    bool torn = e->kind == STUB;
    for (int j = -1; j < M; j++) {
        V3 p = j < 0 ? sink : edge->p[j];
        double w = j < 0 ? 0 : .97;
        tg_vertex(out, (double[16]){p.x, p.y, p.z, 0, 0, 0, torn ? w : band + 3 + w * r, torn ? -5 : 1, 0,
                                    torn ? 6 : kind, n.x, n.y, n.z, 0, 0, 0});
    }
    for (int j = 0; j < M; j++) {
        tg_index(out, 0, k);
        tg_index(out, 0, k + 1 + j);
        tg_index(out, 0, k + 1 + (j + 1) % M);
    }
}

static int ascending(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}
// Arc lengths of the rings: every knot, and near ones at the collars and the foot. The points
// between the knots only where the curve would show.
static int ring_heights(const Tree *t, const Limb *l, int level, double *S) {
    static const double foot[4][7] = {{-.45, -.02, .12, .32, .65, 1.15, 1.9}, {-.45, .08, .45, 1.3}, {-.45, .4}, {-.45}};
    static const int feet[4] = {7, 4, 2, 1};
    double L = l->s[l->n - 1];
    int n = 0;
    if (level == 3) {
        double far[5] = {.1, 1.2, .25 * L, .5 * L, L};
        memcpy(S, far, sizeof far);
        n = 5;
    } else if (level == 2 && l->order) {
        S[0] = 0;
        S[1] = l->s[l->n >> 1];
        S[2] = L;
        n = 3;
    } else {
        bool fine = level == 0 ? (!l->order || (l->r[0] > .16 && !t->R->layers)) : level == 1 && !l->order;
        double fine_hi = !l->order && !t->R->wood_only ? t->clear + 1.5 : 1e9;
        for (int i = 0; i < l->n; i++)
            if ((fine && l->p[i].y <= fine_hi) || i % l->cut == 0 || i == l->n - 1) S[n++] = l->s[i];
        if (!l->order) {
            for (int i = 0; i < feet[level]; i++) if (foot[level][i] + .55 < L) S[n++] = foot[level][i] + .55;
            int m = 0;
            for (int i = 0; i < n; i++) if (S[i] > .05) S[m++] = S[i];
            n = m;
        }
        if (level == 0) for (int c = 0; c < l->nkid; c++) {
            const Limb *b = &t->limb[l->kid[c]];
            if (!(b->r[0] > .10)) continue;
            S[n++] = l->s[b->knot] - 1.5 * b->r[0] - .5 * l->r[b->knot];
            S[n++] = l->s[b->knot] + 1.6 * b->r[0];
        }
    }
    qsort(S, n, sizeof *S, ascending);
    return n;
}

// Broken/snapped top cap for stumps and dead poles, using the broken-wood shader band (V < -4, kind 6).
static void broken_cap(Out *out, const Ring *edge, int M, V3 tip, V3 dir, double r) {
    uint32_t k = out->nv;
    V3 n = unit(mad(dir, TG_UP, .2));
    V3 sink = mad(tip, dir, -r * .25);
    for (int j = -1; j < M; j++) {
        V3 p = j < 0 ? sink : edge->p[j];
        double w = j < 0 ? 0 : .97;
        tg_vertex(out, (double[16]){p.x, p.y, p.z, 0, 0, 0, w, -5, 0, 6, n.x, n.y, n.z, 0, 0, 0});
    }
    for (int j = 0; j < M; j++) {
        tg_index(out, 0, k);
        tg_index(out, 0, k + 1 + j);
        tg_index(out, 0, k + 1 + (j + 1) % M);
    }
}

void tg_wood(Tree *t, int level, Out *out) {
    const Recipe *R = t->R;
    int kind = R->wood_kind, band = R->bark;
    Rings rings = {tg_alloc(t->mem, MAX_RINGS * sizeof(Ring)), 0};
    for (int i = 0; i < t->nlimb && !t->bad; i++) {
        Limb *l = &t->limb[i];
        if (l->dead) continue;
        if (l->order && l->r[0] < THIN[level]) continue;
        int M = sides_for(level, l->r[0], !l->order);
        double L = l->s[l->n - 1];
        double *S = tg_alloc(t->mem, (l->n + 9 + 2 * l->nkid + 5) * sizeof(double));
        int n = ring_heights(t, l, level, S);
        // Scale of the bark paint around the wood. A narrow, stretched paint reads as grooves.
        double wide = mind(TG_PI * l->r[l->order ? 0 : l->cut] * R->grain[0], (l->order ? 12 : 15) * (band < 48 ? 1 : .33));
        rings.n = 0;
        double last = l->order ? collar(t, l, M, level, &rings) : -1;
        bool snapped = !l->order && (R->stump || R->pole);
        for (int k = 0; k < n; k++) {
            double s = S[k];
            if (s <= last + (s >= L ? 0 : .12 * (level ? 1.2 : .85))) continue;
            last = s;
            if (s >= L) {
                Ring *tip = new_ring(t, &rings, L + (l->order ? 1 : -.55));
                if (snapped) {
                    double jag = l->r[l->n - 1] * (R->stump ? .28 : .45);
                    for (int j = 0; j < M; j++) {
                        double a = TG_TAU * j / M;
                        double up = jag * (.55 * tg_sin(2 * a + t->seed * .1) + .45 * tg_sin(5 * a + t->seed * .3));
                        SurfacePoint sp = surface_point(t, l, L, a, 1, level > 1);
                        tip->p[j] = mad(sp.p, l->t[l->n - 1], up);
                    }
                } else {
                    for (int j = 0; j < M; j++) tip->p[j] = l->p[l->n - 1];
                }
                break;
            }
            Ring *ring = new_ring(t, &rings, l->order ? 1 + R->grain[1] * s : R->grain[1] * (s - .55));
            for (int j = 0; j < M; j++) ring->p[j] = surface_point(t, l, s, TG_TAU * j / M, 1, level > 1).p;
        }
        mesh(t, out, &rings, M, (Skin){band + (l->order ? 3 : 0), wide, kind});
        if (snapped && rings.n > 0)
            broken_cap(out, &rings.ring[rings.n - 1], M, l->p[l->n - 1], l->t[l->n - 1], l->r[l->n - 1]);
        if (level) continue;
        // A thin twig holds every third group that sits beside the branch, ending inside the foliage.
        if (!R->layers && !R->wood_only) for (int g = 0; g < l->ngroup; g++) if (l->group[g] % 3 == 0) {
            const Pad *a = &t->pad[l->group[g]];
            if (t->walk && a->c.y < 5.05 && a->c.x * a->c.x + a->c.z * a->c.z < 9.8) continue;
            strand(t, out, &rings, (V3[]){a->foot, a->c}, (double[]){mind(.020, l->r[0] * .45), 0}, 2, 3, kind, band);
        }
        if (l->has_twigs) twigs(t, l, out, &rings, kind, band);
    }
    if (level < 1) for (int i = 0; i < t->nextra; i++) extra(t, &t->extra[i], out, &rings, kind, band);
}
