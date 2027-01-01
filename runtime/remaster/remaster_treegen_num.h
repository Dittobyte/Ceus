// Numbers for the tree generator. Only + - * /, sqrt and 32-bit multiplication, so every PC
// and compiler builds the same tree from a seed. Never use sinf, rand and friends in the generator.
// The Makefile also compiles these files with -ffp-contract=off: GCC ignores the pragma, and one
// fused multiply-add moves a branch by a rounding error that later decides if a leaf fits.
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#pragma STDC FP_CONTRACT OFF

#define TG_PI  3.141592653589793
#define TG_TAU 6.283185307179586
typedef struct { double x, y, z; } V3;
static const V3 TG_UP = {0, 1, 0};

static inline double tg_sin(double x) {
    x -= TG_TAU * floor(x / TG_TAU + .5);
    if (x > TG_PI / 2) x = TG_PI - x;
    if (x < -TG_PI / 2) x = -TG_PI - x;
    double y = x * x;
    return x * (1 + y * (-1. / 6 + y * (1. / 120 + y * (-1. / 5040 + y * (1. / 362880 - y / 39916800)))));
}
static inline double tg_cos(double x) { return tg_sin(x + TG_PI / 2); }
// e^x for the falloffs: halve, take the series, square back.
static inline double tg_exp(double x) {
    if (x < -40) return 0;
    double y = x / 64;
    double e = 1 + y * (1 + y * (.5 + y * (1. / 6 + y * (1. / 24 + y / 120))));
    for (int i = 0; i < 6; i++) e *= e;
    return e;
}
static inline double tg_ln(double x) {
    int k = 0;
    while (x > 1.5) { x /= 2; k++; }
    while (x < .75) { x *= 2; k--; }
    double t = (x - 1) / (x + 1), y = t * t;
    return 2 * t * (1 + y * (1. / 3 + y * (1. / 5 + y * (1. / 7 + y * (1. / 9 + y / 11))))) + k * .6931471805599453;
}
static inline double tg_pow(double x, double y) { return x <= 0 ? 0 : tg_exp(y * tg_ln(x)); }
static inline double clampd(double x, double a, double b) { return x < a ? a : x > b ? b : x; }
static inline double maxd(double a, double b) { return a > b ? a : b; }
static inline double mind(double a, double b) { return a < b ? a : b; }
static inline double absd(double a) { return a < 0 ? -a : a; }
static inline double lerpd(double a, double b, double t) { return a + (b - a) * t; }
static inline double smoothd(double a, double b, double x) {
    double t = clampd((x - a) / (b - a), 0, 1);
    return t * t * (3 - 2 * t);
}
static inline int roundi(double x) { return (int)floor(x + .5); }

// One random stream per job (skeleton, wood, cards, ...). A new draw in one job never changes
// the others. Draw into a variable of its own: C does not order the operands of an expression.
typedef struct { uint32_t a; } Stream;
static inline Stream tg_stream(uint32_t seed, uint32_t job) {
    return (Stream){((seed ^ 0x9e3779b9u) * 0x85ebca6bu) ^ ((job + 1) * 0xc2b2ae35u)};
}
static inline double next(Stream *s) {
    s->a += 0x9e3779b9u;
    uint32_t t = s->a;
    t = (t ^ (t >> 16)) * 0x21f0aaadu;
    t = (t ^ (t >> 15)) * 0x735a2d97u;
    return (t ^ (t >> 15)) / 4294967296.;
}
static inline double range(Stream *s, double lo, double hi) { return lo + (hi - lo) * next(s); }
static inline double spread(Stream *s, double k) { return k * (2 * next(s) - 1); }

static inline V3 v3(double x, double y, double z) { return (V3){x, y, z}; }
static inline V3 add(V3 a, V3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline V3 sub(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline V3 mul(V3 a, double s) { return v3(a.x * s, a.y * s, a.z * s); }
static inline V3 mad(V3 a, V3 b, double s) { return v3(a.x + b.x * s, a.y + b.y * s, a.z + b.z * s); }
static inline V3 mix(V3 a, V3 b, double t) { return v3(lerpd(a.x, b.x, t), lerpd(a.y, b.y, t), lerpd(a.z, b.z, t)); }
static inline double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline double len(V3 a) { return sqrt(dot(a, a)); }
static inline V3 unit(V3 a) { double l = len(a); return l > 1e-12 ? mul(a, 1 / l) : TG_UP; }
static inline V3 cross(V3 a, V3 b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
// Turn v around the unit axis k.
static inline V3 turn(V3 v, V3 k, double angle) {
    double c = tg_cos(angle), s = tg_sin(angle);
    return add(add(mul(v, c), mul(cross(k, v), s)), mul(k, dot(k, v) * (1 - c)));
}
// The part of v at right angles to the unit vector n, length one.
static inline V3 across(V3 v, V3 n) { return unit(mad(v, n, -dot(v, n))); }
