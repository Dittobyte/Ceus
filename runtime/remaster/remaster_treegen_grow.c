// Recipe + seed -> wood skeleton and leaf pads. No meshes here.
// Branches leave a limb only at its knots, and every leaf pad sits on the end of a limb. finish()
// then bends the whole tree softly and fills the pads with small leaf groups.
#include "remaster_treegen_tree.h"
#include <stdlib.h>
#include <string.h>
#define RAD (TG_PI / 180)

double tg_shape(const Recipe *R, double u) {
    double x = clampd(u, 0, .9999) * (R->shapes - 1);
    int i = (int)floor(x);
    return lerpd(R->shape[i], R->shape[i + 1], x - i);
}

static double pick_age(const Recipe *R, uint32_t seed) {
    Stream r = tg_stream(seed, 0);
    double k = next(&r), t = next(&r);
    return k < R->ages[0] ? .22 * t : k < R->ages[0] + R->ages[1] ? .36 + .30 * t : .80 + .20 * t;
}

Limb *tg_limb(Tree *t, int order, int parent, int knot) {
    if (t->nlimb == TG_LIMBS) { t->bad = true; return &t->limb[TG_LIMBS - 1]; }
    Limb *l = &t->limb[t->nlimb];
    *l = (Limb){.order = order, .parent = parent, .knot = knot, .id = t->nlimb++, .pad = -1};
    l->p = tg_alloc(t->mem, TG_POINTS * sizeof(V3));
    return l;
}
static void point(Tree *t, Limb *l, V3 p) {
    if (l->n == TG_POINTS) { t->bad = true; return; }
    l->p[l->n++] = p;
}

static void leaf(Tree *t, Stream *r, Limb *l, double size) {
    const Recipe *R = t->R;
    if (t->nbig == TG_LIMBS) { t->bad = true; return; }
    V3 end = l->p[l->n - 1];
    double rx = t->padR * size * (1 + spread(r, R->pad_spread));
    double ry = rx * R->flat * range(r, .86, 1.16);
    l->pad = t->nbig;
    Pad *a = &t->big[t->nbig++];
    *a = (Pad){.limb = l->id, .c = mad(end, TG_UP, ry * .22), .rx = rx, .ry = ry};
    a->turn = next(r) * TG_TAU;
    for (int i = 0; i < 3; i++) a->wave[i] = next(r) * TG_TAU;
}

static void branch(Tree *t, Stream *r, int order, int parent, int knot, V3 d, double length, double inter) {
    static const double finer[4] = {1, 1, .8, .7}, size[4] = {1, 1.08, .96, .80};
    const Recipe *R = t->R;
    Limb *l = tg_limb(t, order, parent, knot);
    if (t->bad) return;
    int n = (int)maxd(order < 3 ? 2 : 1, roundi(length / (inter * finer[order])));
    V3 q = t->limb[parent].p[knot];
    double flip = next(r) < .5 ? 1 : -1;
    point(t, l, q);
    int every = order == 1 ? R->side.every : R->sub.every, from = order == 1 ? R->side.from : R->sub.from;
    const double *angles = order == 1 ? R->side.angle : R->sub.angle;
    double share = order == 1 ? R->side.length : R->sub.length;
    for (int i = 0; i < n && !t->bad; i++) {
        if (i) {
            // Zigzag from knot to knot, mostly sideways.
            flip = -flip;
            V3 side = turn(TG_UP, d, spread(r, 1.1 * R->limb_wander));
            double angle = flip * R->limb_kink * RAD * range(r, .45, 1.15);
            d = unit(add(turn(d, across(side, d), angle), mul(TG_UP, R->limb_up * (d.y < .85 ? 1 : 0))));
        }
        q = mad(q, d, length / n * range(r, .82, 1.18));
        point(t, l, q);
        if (order < 3 && i + 1 >= from && i + 1 < n && (i + 1 - from) % every == 0) {
            double angle = range(r, angles[0], angles[1]) * RAD;
            V3 axis = across(turn(TG_UP, d, spread(r, .55)), d);
            V3 s = unit(add(turn(d, axis, flip * angle), mul(TG_UP, .06)));
            double next_length = maxd(t->padR * .8, length * share * (1 - .45 * i / n));
            next_length *= range(r, .85, 1.15);
            branch(t, r, order + 1, l->id, i + 1, s, next_length, inter);
        }
    }
    if (!R->wood_only) leaf(t, r, l, size[order]);
}

// The limbs that leave each limb, in the order they grew.
static void link_kids(Tree *t) {
    for (int i = 1; i < t->nlimb; i++) t->limb[t->limb[i].parent].nkid++;
    for (int i = 0; i < t->nlimb; i++) {
        t->limb[i].kid = tg_alloc(t->mem, t->limb[i].nkid * sizeof(int));
        t->limb[i].nkid = 0;
    }
    for (int i = 1; i < t->nlimb; i++) {
        Limb *q = &t->limb[t->limb[i].parent];
        q->kid[q->nkid++] = i;
    }
}

// Pipe model: a limb is as thick as the leaves it carries require. Each fork takes its share, so
// limbs step down at every knot and end in thin twigs.
static void weigh(Tree *t) {
    for (int i = 0; i < t->nlimb; i++) {
        t->limb[i].load = tg_alloc(t->mem, t->limb[i].n * sizeof(double));
        t->limb[i].r = tg_alloc(t->mem, t->limb[i].n * sizeof(double));
    }
    for (int i = t->nlimb - 1; i >= 0; i--) {
        Limb *l = &t->limb[i];
        if (l->dead) continue;
        // Bare limbs carry a little too, for the leaves they have lost.
        double load = l->pad >= 0 && t->big[l->pad].rx > 0 ? t->big[l->pad].rx * t->big[l->pad].rx
                    : t->R->wood_only ? .32 : .12;
        for (int k = l->n - 1; k >= 0; k--) {
            for (int c = 0; c < l->nkid; c++)
                if (t->limb[l->kid[c]].knot == k) load += t->limb[l->kid[c]].load[0];
            l->load[k] = load;
            load *= 1.035;
        }
    }
    double total = t->limb[0].load[1];
    for (int i = 0; i < t->nlimb; i++) {
        Limb *l = &t->limb[i];
        if (l->dead) continue;
        int n = l->n;
        for (int k = 0; k < n; k++) l->r[k] = t->radius * tg_pow(l->load[k] / total, 1 / t->R->taper);
        // The last piece runs out to a point inside the pad, or to a snapped top on poles/stumps.
        if (!l->order && t->R->stump) {
            l->r[n - 1] = l->r[1] * .86;
        } else if (!l->order && t->R->pole) {
            l->r[n - 1] = maxd(.035, l->r[1] * .28);
        } else {
            l->r[n - 1] = t->R->wood_only ? .018 : .012;
            bool forks = false;
            for (int c = 0; c < l->nkid; c++) forks |= t->limb[l->kid[c]].knot == n - 2;
            if (n > 2 && !forks) l->r[n - 2] = maxd(.02, l->r[n - 2] * .78);
        }
    }
}

// Direction of a chain at point i, the mean of the two pieces that meet there.
static V3 way(const V3 *p, int n, int i) {
    V3 zero = {0, 0, 0};
    return unit(add(i ? unit(sub(p[i], p[i - 1])) : zero, i < n - 1 ? unit(sub(p[i + 1], p[i])) : zero));
}
// Turn the straight pieces into a curve through the same knots. Every piece is cut in `cut`, so
// knot k becomes point k * cut.
static void curve(Tree *t, Limb *l, int cut) {
    const V3 *p = l->p;
    int n = l->n, m = 0;
    V3 *q = tg_alloc(t->mem, ((n - 1) * cut + 1) * sizeof(V3));
    double *r = tg_alloc(t->mem, ((n - 1) * cut + 1) * sizeof(double));
    l->cut = cut;
    l->first = len(sub(p[1], p[0]));
    q[m] = p[0];
    r[m++] = l->r[0];
    for (int i = 0; i + 1 < n; i++) {
        double L = len(sub(p[i + 1], p[i]));
        V3 a = mul(way(p, n, i), L), b = mul(way(p, n, i + 1), L);
        for (int k = 1; k <= cut; k++, m++) {
            double s = (double)k / cut, s2 = s * s, s3 = s2 * s;
            q[m] = k == cut ? p[i + 1]
                            : add(add(mul(p[i], 2 * s3 - 3 * s2 + 1), mul(a, s3 - 2 * s2 + s)),
                                  add(mul(p[i + 1], 3 * s2 - 2 * s3), mul(b, s3 - s2)));
            r[m] = k == cut ? l->r[i + 1] : lerpd(l->r[i], l->r[i + 1], s);
        }
    }
    l->p = q;
    l->r = r;
    l->n = m;
}

Pad *tg_group(Tree *t, Stream *r, Limb *l, V3 foot, V3 c, double rx, double ry, double low, V3 dir) {
    if (t->npad == TG_PADS) { t->bad = true; return &t->pad[TG_PADS - 1]; }
    Pad *a = &t->pad[t->npad++];
    *a = (Pad){.limb = l->id, .foot = foot, .dir = dir, .c = {c.x, maxd(c.y, low + ry * .5), c.z}, .rx = rx, .ry = ry};
    a->turn = next(r) * TG_TAU;
    for (int i = 0; i < 3; i++) a->wave[i] = next(r) * TG_TAU;
    return a;
}

typedef struct { V3 ahead, aside; double bow, turn_at, wave, start; } Bend;
static V3 bend(const Tree *t, const Bend *b, V3 q) {
    double y = maxd(0, q.y), s = y / t->height, near = smoothd(0, 2.5, y);
    double wide = 1 + (t->R->widen - 1) * smoothd(t->clear - 1, t->clear + 2.5, q.y);
    return add(v3(q.x * wide, q.y, q.z * wide),
               add(mul(b->ahead, b->bow * tg_sin(TG_PI * b->turn_at * s)),
                   mul(b->aside, near * b->bow * .30 * (tg_sin(TG_TAU * y / b->wave + b->start) - tg_sin(b->start)))));
}

// A pad is the envelope of several groups of different size on its dome.
static void fill_pad(Tree *t, Stream *r, const Bend *b, int i) {
    const Recipe *R = t->R;
    Pad *a = &t->big[i];
    Limb *l = &t->limb[a->limb];
    V3 end = l->p[l->n - 1], root = l->p[l->n - 1 - l->cut];
    double phase = next(r);
    a->c = bend(t, b, a->c);
    int count = (int)maxd(4, roundi(R->group_per * tg_pow(a->rx / t->padR, 1.5)));
    for (int j = 0; j < count; j++) {
        double h = lerpd(-.10, .95, fmod(phase + j * .6180339887, 1)), phi = a->turn + j * 2.39996 + spread(r, .4);
        double ring = sqrt(1 - h * h), out = R->group_reach * range(r, .78, 1.16);
        double rx = a->rx * R->group_size * range(r, .72, 1.28);
        V3 foot = mix(root, end, range(r, .25, .9));
        V3 c = add(a->c, v3(a->rx * out * ring * tg_cos(phi), a->ry * out * h, a->rx * out * ring * tg_sin(phi)));
        double ry = rx * R->flat * range(r, .86, 1.14);
        tg_group(t, r, l, foot, c, rx, ry, a->low, v3(0, 0, 0));
    }
}
// Loose groups along the branches close the gaps between the pads.
static void bridge_pads(Tree *t, Stream *r) {
    const Recipe *R = t->R;
    int full = t->npad;
    for (int i = 0; i < t->nlimb; i++) {
        Limb *l = &t->limb[i];
        if (l->dead) continue;
        if (l->order != 1 && l->order != 2) continue;
        int n = l->n - 1;
        for (int k = (int)ceil(n * .42); k < n; k++) for (int j = 0; j < 2; j++) {
            bool take = next(r) < R->group_bridge;
            double f = next(r), rx = t->padR * range(r, .34, .60);
            V3 foot = mix(l->p[k], l->p[k + 1], f), side = across(TG_UP, sub(l->p[k + 1], l->p[k]));
            double aside = rx * spread(r, 1.5), above = rx * range(r, .1, 1.1);
            V3 c = add(foot, add(mul(side, aside), v3(0, above, 0)));
            double from = sqrt(c.x * c.x + c.z * c.z), low = t->walk && from < 3.2 + rx ? 5.15 : .9;
            if (!take || c.y < low + rx * .4) continue;
            bool inside = false;
            for (int m = 0; m < t->npad && !inside; m++) {
                V3 d = sub(c, t->pad[m].c);
                inside = dot(d, d) < (m < full ? .30 : 1.2) * t->pad[m].rx * t->pad[m].rx;
            }
            if (!inside) tg_group(t, r, l, foot, c, rx, rx * R->flat * range(r, .86, 1.14), low, v3(0, 0, 0));
        }
    }
}

// The skeleton is complete. Nothing below adds or removes a limb.
static void finish(Tree *t, const int *kept, int nkept) {
    Stream r = tg_stream(t->seed, 5);
    // One slow bend for the whole tree, out and back, and a shorter one across.
    double a = next(&r) * TG_TAU;
    Bend b = {.ahead = {tg_sin(a), 0, tg_cos(a)}};
    b.aside = v3(b.ahead.z, 0, -b.ahead.x);
    b.bow = at_age(t->R->bow, t->age) * t->height * range(&r, .6, 1.3);
    b.turn_at = range(&r, .9, 1.35);
    b.wave = range(&r, 4.5, 7);
    b.start = next(&r) * TG_TAU;
    for (int i = 0; i < t->nlimb; i++) {
        Limb *l = &t->limb[i];
        if (l->dead) continue;
        for (int k = 0; k < l->n; k++) l->p[k] = bend(t, &b, l->p[k]);
        curve(t, l, l->order < 2 ? 3 : l->order < 3 ? 2 : 1);
    }
    for (int i = 1; i < t->nlimb; i++)
        if (!t->limb[i].dead) t->limb[i].knot *= t->limb[t->limb[i].parent].cut;

    if (t->R->wood_only) return;
    if (t->R->layers) tg_conifer_groups(t, &r);
    else {
        for (int i = 0; i < nkept; i++) fill_pad(t, &r, &b, kept[i]);
        bridge_pads(t, &r);
    }
    for (int i = 0; i < t->npad; i++) t->limb[t->pad[i].limb].ngroup++;
    for (int i = 0; i < t->nlimb; i++) {
        t->limb[i].group = tg_alloc(t->mem, t->limb[i].ngroup * sizeof(int));
        t->limb[i].ngroup = 0;
    }
    Crown crown = {.lo = 1e9};
    double sum = 0;
    for (int i = 0; i < t->npad; i++) {
        const Pad *p = &t->pad[i];
        Limb *l = &t->limb[p->limb];
        l->group[l->ngroup++] = i;
        double w = p->rx * p->rx;
        crown.c = mad(crown.c, p->c, w);
        sum += w;
        crown.lo = mind(crown.lo, p->c.y - p->ry);
        crown.hi = maxd(crown.hi, p->c.y + p->ry);
    }
    crown.c = mul(crown.c, 1 / sum);
    for (int i = 0; i < t->npad; i++) {
        V3 d = sub(t->pad[i].c, crown.c);
        crown.wide = maxd(crown.wide, sqrt(d.x * d.x + d.z * d.z) + t->pad[i].rx);
    }
    t->crown = crown;
    if (!t->npad) t->bad = true;
}

// Trunk with its limbs. It gives way a little at each limb, so it is never a smooth S.
static void fork_tree(Tree *t, Stream *r, double reach) {
    const Recipe *R = t->R;
    double H = t->height, clear = t->clear, padR = t->padR, age = t->age, inter = at_age(R->internode, age);
    Limb *trunk = tg_limb(t, 0, -1, 0);
    int count = roundi(at_age(R->limbs, age) + spread(r, .8));
    double heading = next(r) * TG_TAU, lean = at_age(R->lean, age) * RAD;
    V3 dir = unit(v3(tg_sin(heading) * tg_sin(lean), 1, tg_cos(heading) * tg_sin(lean)));
    V3 p = {0, 0, 0};
    point(t, trunk, v3(0, -.55, 0));
    point(t, trunk, p);
    int low = (int)maxd(1, roundi(clear / (1.5 * inter + .6)));
    for (int i = 0; i < low; i++) {
        V3 axis = turn(across(v3(1, 0, 0), dir), dir, next(r) * TG_TAU);
        if (i) {
            double angle = at_age(R->kink, age) * RAD * range(r, .5, 1);
            dir = unit(add(turn(dir, axis, angle), mul(TG_UP, .16)));
        }
        p = mad(p, dir, clear / low / maxd(.8, dir.y));
        point(t, trunk, p);
    }
    double azimuth = next(r) * TG_TAU;
    double top = H - padR * R->flat * .9, rise = (top - p.y) / count;
    for (int i = 0; i < count && !t->bad; i++) {
        // Limbs turn around the trunk by the golden angle and get steeper and shorter towards
        // the top, following the crown outline.
        double u = (i + .25) / count;
        azimuth += 2.39996 + spread(r, .45);
        double steep = lerpd(R->steep[0], R->steep[1], u) * RAD * range(r, .86, 1.12);
        V3 out = {tg_sin(azimuth), 0, tg_cos(azimuth)};
        V3 d = unit(add(mul(out, tg_sin(steep)), mul(TG_UP, tg_cos(steep))));
        double y = (p.y - clear) / (top - clear);
        double wide = reach * tg_shape(R, y + .18) * range(r, .80, 1.10) - padR * .55;
        double length = clampd(wide / tg_sin(steep), inter * 1.3,
                               maxd(inter * 1.3, (top - p.y) * .92 / maxd(.35, tg_cos(steep))));
        branch(t, r, 1, 0, trunk->n - 1, d, length, inter);
        double away = R->yield[0] + (R->yield[1] - R->yield[0]) * next(r);
        dir = unit(add(add(dir, mul(out, -tg_sin(away * RAD))), mul(TG_UP, .22)));
        // Pull the leader back over the foot.
        dir = unit(add(dir, v3(-p.x * .03, 0, -p.z * .03)));
        p = mad(p, dir, rise * range(r, .78, 1.16) / maxd(.75, dir.y));
        point(t, trunk, p);
    }
    if (!R->wood_only) leaf(t, r, trunk, 1.06);
}

// Short weathered stump: one fluted trunk with slight lean, no limbs.
static void stump_tree(Tree *t, Stream *r) {
    const Recipe *R = t->R;
    Limb *trunk = tg_limb(t, 0, -1, 0);
    double H = t->height, heading = next(r) * TG_TAU, lean = at_age(R->lean, t->age) * RAD;
    V3 dir = unit(v3(tg_sin(heading) * tg_sin(lean), 1, tg_cos(heading) * tg_sin(lean)));
    point(t, trunk, v3(0, -.55, 0));
    point(t, trunk, v3(0, 0, 0));
    point(t, trunk, mad(v3(0, 0, 0), dir, H * .52));
    point(t, trunk, mad(v3(0, 0, 0), dir, H));
}

// Tall weathered pole: slightly kinked trunk with a few short broken upper forks.
static void pole_tree(Tree *t, Stream *r, double reach) {
    const Recipe *R = t->R;
    double H = t->height, clear = t->clear, age = t->age, inter = at_age(R->internode, age);
    Limb *trunk = tg_limb(t, 0, -1, 0);
    double heading = next(r) * TG_TAU, lean = at_age(R->lean, age) * RAD;
    V3 dir = unit(v3(tg_sin(heading) * tg_sin(lean), 1, tg_cos(heading) * tg_sin(lean)));
    V3 p = {0, 0, 0};
    point(t, trunk, v3(0, -.55, 0));
    point(t, trunk, p);
    int segs = (int)maxd(3, roundi(H / maxd(1.2, inter)));
    double step = H / segs, az = next(r) * TG_TAU;
    for (int i = 0; i < segs && !t->bad; i++) {
        V3 axis = turn(across(v3(1, 0, 0), dir), dir, next(r) * TG_TAU);
        if (i) {
            double angle = at_age(R->kink, age) * RAD * range(r, .4, 1);
            dir = unit(add(turn(dir, axis, angle), mul(TG_UP, .22)));
        }
        p = mad(p, dir, step / maxd(.8, dir.y));
        point(t, trunk, p);
        if (p.y >= clear && i + 1 < segs && next(r) < .45) {
            az += 2.39996 + spread(r, .6);
            double steep = range(r, R->steep[1], R->steep[0]) * RAD;
            V3 out = {tg_sin(az), 0, tg_cos(az)};
            V3 d = unit(add(mul(out, tg_sin(steep)), mul(TG_UP, tg_cos(steep))));
            double blen = clampd(reach * range(r, .45, .95), .5, 1.8);
            Limb *b = tg_limb(t, 1, 0, trunk->n - 1);
            if (!t->bad) {
                point(t, b, p);
                V3 mid = mad(p, d, blen * .55);
                point(t, b, mid);
                V3 d2 = unit(add(d, v3(spread(r, .35), range(r, .05, .35), spread(r, .35))));
                point(t, b, mad(mid, d2, blen * .45));
            }
        }
    }
}

// Long upper limbs can overshoot. Press the crown down to the tree's height.
static V3 press(double clear, double k, V3 q) { return q.y > clear ? v3(q.x, clear + (q.y - clear) * k, q.z) : q; }
static void press_crown(Tree *t) {
    double peak = 0;
    for (int i = 0; i < t->nbig; i++) peak = maxd(peak, t->big[i].c.y + t->big[i].ry);
    if (!(peak > t->height)) return;
    double k = (t->height - t->clear) / (peak - t->clear);
    for (int i = 0; i < t->nlimb; i++)
        for (int j = 0; j < t->limb[i].n; j++) t->limb[i].p[j] = press(t->clear, k, t->limb[i].p[j]);
    for (int i = 0; i < t->nbig; i++) t->big[i].c = press(t->clear, k, t->big[i].c);
}

static int larger_pad(const void *a, const void *b) {
    const Pad *p = *(Pad *const *)a, *q = *(Pad *const *)b;
    return p->rx > q->rx ? -1 : p->rx < q->rx ? 1 : p < q ? -1 : 1;
}
// Keep the space under the crown free, then make room between the pads.
static int fit_pads(Tree *t, int *kept) {
    const Recipe *R = t->R;
    Pad **order = tg_alloc(t->mem, t->nbig * sizeof *order);
    int n = 0, nkept = 0;
    for (int i = 0; i < t->nbig; i++) {
        Pad *a = &t->big[i];
        double from = sqrt(a->c.x * a->c.x + a->c.z * a->c.z);
        a->low = t->walk && from < 3.2 + a->rx ? 5.15 : .9;
        double lift = a->low + a->ry * .45 - a->c.y;
        if (lift > a->ry * .8 && lift > 0) a->rx = 0;
        else if (lift > 0) {
            a->c = mad(a->c, TG_UP, lift);
            Limb *l = &t->limb[a->limb];
            if (l->order > 0 && l->n >= 2) l->p[l->n - 1].y += lift;
        }
        if (a->rx > 0) order[n++] = a;
    }
    qsort(order, n, sizeof *order, larger_pad);
    for (int i = 0; i < n; i++) {
        Pad *a = order[i];
        double fit = 1;
        for (int j = 0; j < nkept; j++) {
            const Pad *b = &t->big[kept[j]];
            V3 d = sub(a->c, b->c);
            double gap = sqrt(d.x * d.x + d.z * d.z + d.y * d.y / (R->flat * R->flat)) / (R->apart * (a->rx + b->rx));
            if (gap < fit) fit = gap;
        }
        if (fit < .62) { a->rx = 0; continue; }
        a->rx *= fit;
        a->ry *= fit;
        // Keep the limb tip tucked inside the pad after any shrink.
        Limb *l = &t->limb[a->limb];
        if (l->order > 0 && l->n >= 2) {
            V3 *tip = &l->p[l->n - 1];
            if (tip->y < a->c.y - a->ry * .30) tip->y = a->c.y - a->ry * .30;
        }
        kept[nkept++] = (int)(a - t->big);
    }
    return nkept;
}

// Prune limbs whose leaf pad was dropped and that carry no live descendants, and trim any bare
// tail extending past a limb's last live fork so no leafless sticks poke out into the sky.
static void prune_dead(Tree *t) {
    bool *alive = tg_alloc(t->mem, t->nlimb * sizeof(bool));
    for (int i = t->nlimb - 1; i >= 0; i--) {
        Limb *l = &t->limb[i];
        bool has_pad = l->pad >= 0 && t->big[l->pad].rx > 0;
        int last_knot = -1;
        for (int c = 0; c < l->nkid; c++) {
            int cid = l->kid[c];
            if (alive[cid] && t->limb[cid].knot > last_knot) last_knot = t->limb[cid].knot;
        }
        if (i > 0 && !has_pad && last_knot < 0) {
            l->dead = true;
            continue;
        }
        alive[i] = true;
        if (!has_pad && last_knot > 0 && last_knot + 1 < l->n) l->n = last_knot + 1;
    }
    for (int i = 0; i < t->nlimb; i++) {
        Limb *l = &t->limb[i];
        int m = 0;
        for (int c = 0; c < l->nkid; c++)
            if (!t->limb[l->kid[c]].dead) l->kid[m++] = l->kid[c];
        l->nkid = m;
    }
}

void tg_grow(Tree *t, double age) {
    const Recipe *R = t->R;
    Stream r = tg_stream(t->seed, 1);
    t->age = age = age >= 0 ? age : pick_age(R, t->seed);
    t->limb = tg_alloc(t->mem, TG_LIMBS * sizeof(Limb));
    t->big = tg_alloc(t->mem, TG_LIMBS * sizeof(Pad));
    t->pad = tg_alloc(t->mem, TG_PADS * sizeof(Pad));
    int *kept = tg_alloc(t->mem, TG_LIMBS * sizeof(int)), nkept = 0;
    t->height = at_age(R->height, age) * range(&r, .92, 1.08);
    t->radius = at_age(R->trunk, age) * range(&r, .88, 1.12);
    double reach = at_age(R->crown, age) * .5 * range(&r, .88, 1.12);
    t->clear = at_age(R->clear, age) * range(&r, .92, 1.10);
    t->walk = age >= R->walk;
    t->padR = at_age(R->pad, age);
    if (R->stump) {
        stump_tree(t, &r);
        if (t->bad) return;
        link_kids(t);
    } else if (R->pole) {
        pole_tree(t, &r, reach);
        if (t->bad) return;
        link_kids(t);
    } else if (R->wood_only) {
        fork_tree(t, &r, reach);
        if (t->bad) return;
        link_kids(t);
    } else if (R->layers) {
        // Boughs cannot be lifted like pads, so a walkable conifer starts high enough for its
        // lowest boughs to hang.
        tg_conifer(t, &r, t->height, t->walk ? maxd(t->clear, 6.5) : t->clear, reach);
        if (t->bad) return;
        link_kids(t);
    } else {
        fork_tree(t, &r, reach);
        if (t->bad) return;
        link_kids(t);
        press_crown(t);
        nkept = fit_pads(t, kept);
        prune_dead(t);
    }
    weigh(t);
    finish(t, kept, nkept);
}

// Conifers: one straight leader and uneven rings of boughs. Each bough leaves the trunk slightly
// up, sags and lifts its tip again.
static void conifer_pad(Tree *t, Stream *r, Limb *l, V3 c, double rx) {
    if (t->nbig == TG_LIMBS) { t->bad = true; return; }
    l->pad = t->nbig;
    t->big[t->nbig++] = (Pad){.limb = l->id, .c = c, .rx = rx, .ry = rx * t->R->flat, .turn = next(r) * TG_TAU, .low = .9};
}
void tg_conifer(Tree *t, Stream *r, double H, double clear, double reach) {
    const Recipe *R = t->R;
    double gap = at_age(R->gap, t->age);
    Limb *trunk = tg_limb(t, 0, -1, 0);
    int rings = (int)maxd(6, roundi((H - clear) / gap));
    point(t, trunk, v3(0, -.55, 0));
    point(t, trunk, v3(0, 0, 0));
    point(t, trunk, v3(0, clear * .5, 0));
    double azimuth = next(r) * TG_TAU;
    for (int i = 0; i < rings && !t->bad; i++) {
        double u = (double)i / rings, y = clear + (H - clear - .5) * u + spread(r, .12) * gap;
        double x = spread(r, .05), z = spread(r, .05);
        V3 from = {x, y, z};
        point(t, trunk, from);
        int count = (int)maxd(2, roundi(lerpd(R->boughs[0], R->boughs[1], u) + spread(r, .7)));
        azimuth += 1.1 + spread(r, .4);
        for (int j = 0; j < count && !t->bad; j++) {
            double phi = azimuth + TG_TAU * (j + spread(r, .24)) / count;
            V3 out = {tg_sin(phi), 0, tg_cos(phi)}, side = {out.z, 0, -out.x};
            // Some boughs are short, so the outline breaks up and sky shows through.
            bool cut = next(r) < .2;
            double length = reach * tg_shape(R, u) * (cut ? range(r, .45, .7) : range(r, .82, 1.14));
            length = maxd(.45, length);
            double rise = lerpd(R->rise[0], R->rise[1], u), sag = lerpd(R->sag[0], R->sag[1], u) * length;
            double sway = spread(r, .10) * length;
            Limb *b = tg_limb(t, 1, 0, trunk->n - 1);
            if (t->bad) return;
            int n = length > 1.6 ? 4 : 2;
            point(t, b, from);
            for (int k = 1; k <= n; k++) {
                double s = (double)k / n;
                V3 pt = add(mad(mad(from, out, length * s), side, sway * tg_sin(TG_PI * s)),
                            mul(TG_UP, length * rise * s - sag * tg_sin(TG_PI * .72 * s)));
                if (pt.y < .95) pt.y = .95;
                point(t, b, pt);
            }
            conifer_pad(t, r, b, b->p[n - 1], length * .42);
        }
    }
    point(t, trunk, v3(0, H, 0));
    conifer_pad(t, r, trunk, v3(0, H - .5, 0), .5);
}
// Leaf groups of a bough: a row along it that narrows to the tip.
void tg_conifer_groups(Tree *t, Stream *r) {
    for (int j = 0; j < t->nlimb; j++) {
        Limb *l = &t->limb[j];
        int n = l->n - 1;
        V3 a = l->p[0], b = l->p[n];
        if (!l->order) {
            for (int i = 0; i < 3; i++)
                tg_group(t, r, l, b, v3(b.x, b.y - .15 - .48 * i, b.z), .42 + .16 * i, .45, .9,
                         v3(tg_sin(i * 2.4), .9, tg_cos(i * 2.4)));
            continue;
        }
        double length = sqrt((b.x - a.x) * (b.x - a.x) + (b.z - a.z) * (b.z - a.z));
        V3 dir = unit(v3(b.x - a.x, 0, b.z - a.z)), side = {dir.z, 0, -dir.x};
        int count = (int)maxd(2, roundi(length * 1.35));
        for (int i = 0; i < count; i++) {
            double f = count > 1 ? lerpd(.30, 1.0, (double)i / (count - 1)) : 1.0, x = f * n;
            int k = (int)mind(n - 1, floor(x));
            V3 foot = mix(l->p[k], l->p[k + 1], x - k);
            double wide = length * .22 * (1.12 - f), s = i % 2 ? 1 : -1;
            double rx = maxd(.46, mind(1.25, length * lerpd(.25, .18, f))) * range(r, .85, 1.15);
            double aside = (i == count - 1) ? 0 : s * wide * range(r, .3, 1);
            double above = spread(r, .05) * length;
            V3 c = add(foot, add(mul(side, aside), v3(0, above, 0)));
            tg_group(t, r, l, foot, c, rx, rx * t->R->flat, .9, unit(add(dir, mul(side, s * .55 * (1.2 - f)))));
        }
    }
}
