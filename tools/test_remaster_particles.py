"""Ambient particles on the CPU: how many dandelion seeds a camera sees, and that nothing jumps from frame to frame.

The code is taken from particles.vert.glsl and falling.inc as it is and compiled (a few small types stand in for
GLSL's), so the test follows it instead of copying it. --print shows the numbers without checking them;
--shader FILE and --falling FILE test another version, such as an older one.
"""
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADER = ROOT / "runtime/remaster/shaders/particles.vert.glsl"

HEAD = r"""
#include <cmath>
#include <cstdio>
#include <algorithm>
typedef unsigned int uint;
struct vec2 { float x, y; vec2(float a = 0) : x(a), y(a) {} vec2(float a, float b) : x(a), y(b) {} };
struct vec3 { float x, y, z; vec3(float a = 0) : x(a), y(a), z(a) {} vec3(float a, float b, float c) : x(a), y(b), z(c) {} };
struct vec4 { float x, y, z, w; vec4(float a = 0, float b = 0, float c = 0, float d = 0) : x(a), y(b), z(c), w(d) {}
              vec4(vec3 v, float d) : x(v.x), y(v.y), z(v.z), w(d) {} };
struct ivec2 { int x, y; ivec2(int a, int b) : x(a), y(b) {} ivec2(vec2 v) : x((int)v.x), y((int)v.y) {} };
static vec2 operator+(vec2 a, vec2 b) { return {a.x + b.x, a.y + b.y}; }
static vec2 operator-(vec2 a, vec2 b) { return {a.x - b.x, a.y - b.y}; }
static vec2 operator+(vec2 a, float s) { return {a.x + s, a.y + s}; }
static vec2 operator*(float s, vec2 a) { return {a.x * s, a.y * s}; }
static vec2 operator*(vec2 a, vec2 b) { return {a.x * b.x, a.y * b.y}; }
static vec2 operator*(vec2 a, float s) { return {a.x * s, a.y * s}; }
static vec2 operator/(vec2 a, float s) { return {a.x / s, a.y / s}; }
static vec3 operator+(vec3 a, vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static vec3 operator-(vec3 a, vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static vec3 operator*(float s, vec3 a) { return {a.x * s, a.y * s, a.z * s}; }
static vec3 operator-(vec3 a) { return {-a.x, -a.y, -a.z}; }
static vec3 operator*(vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static ivec2 operator-(ivec2 a, ivec2 b) { return {a.x - b.x, a.y - b.y}; }
static vec2 Vec2(ivec2 a) { return {(float)a.x, (float)a.y}; }
static vec2 xz(vec4 v) { return {v.x, v.z}; }
static vec3 xyz(vec4 v) { return {v.x, v.y, v.z}; }
static float dot(vec2 a, vec2 b) { return a.x * b.x + a.y * b.y; }
static float dot(vec3 a, vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static float length(vec2 a) { return sqrtf(dot(a, a)); }
static float distance(vec3 a, vec3 b) { return sqrtf(dot(a - b, a - b)); }
static float length(vec3 a) { return sqrtf(dot(a, a)); }
static vec3 normalize(vec3 a) { return a * (1 / length(a)); }
static vec3 cross(vec3 a, vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static vec2 abs(vec2 a) { return {fabsf(a.x), fabsf(a.y)}; }
static vec3 xyx(vec2 a) { return {a.x, a.y, a.x}; }
static float fract(float a) { return a - floorf(a); }
static vec2 floor(vec2 a) { return {floorf(a.x), floorf(a.y)}; }
static float mod(float a, float b) { return a - b * floorf(a / b); }
static float clamp(float v, float a, float b) { return std::min(std::max(v, a), b); }
static float mix(float a, float b, float t) { return a + (b - a) * t; }
static vec3 mix(vec3 a, vec3 b, float t) { return a + (b - a) * t; }
static float smoothstep(float a, float b, float v) { float t = clamp((v - a) / (b - a), 0, 1); return t * t * (3 - 2 * t); }
static float max(float a, float b) { return a > b ? a : b; }
static float min(float a, float b) { return a < b ? a : b; }

// What main() has at that point; the ground is flat at 0 and the camera stands behind the player.
static vec4 eyeTime(500, 2.0f, 500, 0), wind(0, .5f, 0, 1750);
static vec2 flow, side, camFwd, corner;
static int area, tz, weather;
static float now, amount, windStr, heading = 0, waterY = -.5f;
static bool calmWeather, sunnyDay, duskNight;
static vec4 key(.5f, .7f, .5f, 0), counts(32, 0, 0, 0), flower[32], waterfall[8];
static float groundSlope(vec2) { return area == 2 ? 0 : .25f; }
static vec2 groundSample(vec2) { return {0, 0}; }
static bool groundRejected(float) { return false; }
static void killVertex() {}
static void billboardBasis(vec3, float, vec3 &, vec3 &) {}

static int seen, bright;          // seeds on screen at all / that stand out
static float tallest, near_dist;  // pixels at 1080p; metres
static double ink;                // pixels x opacity x light
static bool drawn; static vec3 at; static float shown;  // the last particle, for the frame by frame check
static void emitQuad(vec3 p, vec3, vec3, vec2 half, vec2, float alpha, float lit, vec4, vec4) {
    drawn = true, at = p, shown = alpha;
    const float f = 1.9f;  // (about 55 degrees high)
    vec3 d = p - xyz(eyeTime);
    float z = dot(vec2(d.x, d.z), camFwd), x = dot(vec2(d.x, d.z), {-camFwd.y, camFwd.x});
    if (alpha < .05f || z < .1f || fabsf(x * f / z) > 16.f / 9 || fabsf(d.y * f / z) > 1) return;
    float h = half.y * f / z * 1080, w = half.x * f / z * 1080;
    seen++;
    if (alpha * lit > .5f) bright++;
    ink += w * h * alpha * lit;
    if (alpha > .2f) tallest = max(tallest, h), near_dist = std::min(near_dist, distance(p, xyz(eyeTime)));
}
"""

TAIL = r"""
static void setTime() {
    calmWeather = weather != 3 && weather != 4 && weather != 7 && weather != 8;
    sunnyDay = tz <= 1 && weather == 1, duskNight = tz >= 2;
}

// Two minutes at 60 Hz with a camera that walks and turns: a particle that can be seen goes on from where it was.
static void steady(const char *name, int a, int zone, int sky) {
    static vec3 was[2624]; static float alpha[2624];
    area = a, tz = zone, weather = sky, amount = 1;
    setTime();
    for (float &v : alpha) v = 0;
    int hops = 0, pops = 0, back = 0, seen = 0;
    for (int t = 0; t < 60 * 120; t++) {
        now = eyeTime.w = 1000 + t / 60.f;
        wind.z = fmodf(now * .2585f, 628.31853f);
        eyeTime.x = 500 + 3 * now - 3000 + 4 * sinf(now * .4f), eyeTime.z = 500 + 2.f * (now - 1000);
        float turn = 2.2f * sinf(now * .5f);
        camFwd = vec2(cosf(turn), sinf(turn));
        for (int i = 0; i < 2624; i++) {
            drawn = false, shown = 0;
            ambient(i);
            if (!drawn) shown = 0;
            if (t) {
                float d = drawn && alpha[i] > 0 ? length(at - was[i]) : 0;
                // (.04: about what one sees; rain falls 0.32 m a frame)
                if (d > .5f && std::min(shown, alpha[i]) > .04f) hops++;
                else if (fabsf(shown - alpha[i]) > .2f) pops++;
                seen += shown > .04f;
                // along the wind, leaving out the sideways flutter (fireflies and motes wander on purpose)
                if (i >= 896 && i < 2112 && d < .5f && shown > .04f && alpha[i] > .04f && at.x < was[i].x - .003f) back++;
            }
            was[i] = at, alpha[i] = shown;
        }
    }
    printf("%s %d %d %d %d\n", name, hops, pops, back, seen);
}

// fps: the remaster's clock counts 1/180 s and a picture adds 180 / fps of them (frame_rate.h)
static void run(const char *name, int a, int zone, int sky, float amt, int fps) {
    area = a, tz = zone, weather = sky, amount = amt;
    seen = bright = 0, tallest = 0, near_dist = 1e9f, ink = 0;
    int frames = 0;
    setTime();
    for (int dir = 0; dir < 8; dir++) {
        eyeTime.x = 400 + dir * 3.1f, eyeTime.z = 600 + dir * 5.3f;  // (below 100% only some rows of cells are used)
        camFwd = vec2(cosf(dir * .7854f + .2f), sinf(dir * .7854f + .2f));
        for (int t = 0; t < 180 * 60; t += 180 / fps, frames++) {
            now = eyeTime.w = 1000 + t / 180.f;
            wind.z = fmodf(now * .92f, 628.31853f);
            for (int idx = 0; idx < 512; idx++) ambient(896 + idx);
        }
    }
    printf("%s %.3f %.3f %.1f %.2f %.1f\n", name, (double)seen / frames, (double)bright / frames, tallest, near_dist, ink / frames);
}
int main() {
    flow = vec2(1, 0), side = vec2(0, 1), windStr = wind.y;
    run("day30", 1, 1, 1, 1, 30);
    run("day45", 1, 1, 1, 1, 45);
    run("day60", 1, 1, 1, 1, 60);
    run("night", 1, 3, 1, 1, 30);
    run("village", 6, 1, 1, 1, 30);
    run("half", 1, 1, 1, .5f, 30);
    run("double", 1, 1, 1, 2, 30);
    run("off", 1, 1, 1, 0, 30);
    run("storm", 1, 1, 7, 1, 30);
    for (int i = 0; i < 32; i++) flower[i] = vec4(600 + 11.f * (i % 8), .3f, 560 + 12.f * (i / 8), i % 4 + .9f);
    steady("steady-fieldlands", 1, 1, 1);
    steady("steady-night", 1, 3, 1);
    steady("steady-mirelands", 2, 1, 1);
    steady("steady-coastlands", 3, 1, 1);
    steady("steady-highlands", 4, 1, 1);
    steady("steady-icelands", 5, 1, 1);
    steady("steady-village", 6, 1, 1);
    steady("steady-rain", 1, 1, 7);
    steady("steady-snow", 5, 1, 8);
}
"""


FALL = r"""
#include "remaster/remaster_mesh.h"
#include "remaster/remaster_particles.h"
#include "remaster/remaster_treegen.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define LOG(...) (void)0
// One oak with one crown on flat ground stands in for the renderer's trees.
enum { VEG_TREE = 0 };
typedef struct { int x; } VegModel;
static VegModel model;
static RemasterVegetation veg_frame[1];
static int veg_trace; static unsigned remaster_frame_id;
static bool remaster_still(void) { return false; }
static int remaster_variety_kind(const char *m) { (void)m; return TREEGEN_OAK; }
static size_t remaster_tree_nearby_(RemasterTreeSource *s) {
    memset(s, 0, sizeof *s);
    s->id = 77, s->world[0] = s->world[5] = s->world[10] = s->world[15] = 1;
    return 1;
}
#define remaster_tree_nearby(eye, far, s, n) remaster_tree_nearby_(s)
static TreegenResult the_tree;
#define seeded_at(m, w) (&the_tree)
#define remaster_tree_ground(x, z, y, n) (*(y) = 0, (void)(n), true)
#define veg_model(a, b) (&model)
#define veg_upload(a, b) true
CLOCK_FADE
#include "FALLING"
int main(void) {
    the_tree.age = 1, the_tree.crowns = 1;
    the_tree.crown[0][1] = 9, the_tree.crown[0][3] = 3;
    fall.amount = 100;
    RemasterVegetation *v = veg_frame;
    v->time[2] = 1, v->look[30][1] = .3f, v->look[30][3] = 1750;
    static float was[FALL_MAX][16];
    unsigned had = 0, slid = 0, back = 0, hops = 0, seen = 0, n;
    for (int t = 0; t < 60 * 120; t++) {
        v->time[0] = 1000 + t / 60.f;
        v->look[31][0] = fmodf(v->time[0] * .2585f, 628.31853f);
        fall_prepare();
        n = fall.count[0];
        for (unsigned i = 0; n == had && i < n; i++) {
            float *p = fall.world[0][i], *q = was[i], dx = p[12] - q[12], dz = p[14] - q[14];
            float size = sqrtf(p[0] * p[0] + p[2] * p[2]);
            seen++;
            if (size < .02f) continue;
            if (fabsf(dx) + fabsf(dz) > .5f) hops++;
            else if (p[13] < .0341f && q[13] < .0341f && fabsf(dx) + fabsf(dz) > .0005f) slid++;
            else if (p[13] > .0341f && dx < -.002f) back++;
        }
        memcpy(was, fall.world[0], sizeof was), had = n;
    }
    // The clock's wrap: nothing may be showing on either side.
    float wrap = 0;
    for (int k = 0; k < 2; k++) {
        v->time[0] = k ? 0.001f : 8191.999f;
        fall_prepare();
        for (unsigned i = 0; i < fall.count[0]; i++) wrap = fmaxf(wrap, fabsf(fall.world[0][i][0]) + fabsf(fall.world[0][i][2]));
    }
    printf("leaves %u %u %u %u %.4f\n", hops, slid, back, seen, wrap);
    return 0;
}
"""


def function(src: str, name: str) -> str:
    return re.search(rf"^\w+ {name}\([^\n]*\}}$|^\w+ {name}\(.*?^\}}", src, re.S | re.M).group(0)


def compiler(kind: str, fallback: str) -> list[str]:
    return shlex.split(os.environ.get(kind, "")) or [shutil.which(fallback) or shutil.which("clang") or fallback]


def measure(src: str) -> dict[str, list[float]]:
    names = ("hash1", "rand1", "gustAt", "wrapGridCell", "gridBase", "spanPlace", "spanFade", "driftTime", "hashCell")
    parts = [function(src, n) for n in names if f" {n}(" in src]
    a, b = src.index("// --- 2A. FIREFLIES"), src.index("    rem -= ambSlots;")
    body = src[a:b].rstrip()
    assert body.endswith("}")
    code = "\n".join(parts) + "\nstatic void ambient(int rem) {\n" + body[:-1] + "\n}\n"
    code = re.sub(r"\bp\.xz \+= (.*?);", r"{ vec2 o_ = \1; p.x += o_.x; p.z += o_.y; }", code)
    code = re.sub(r"\b(\w+)\.(xyz|xz|xyx)\b", r"::\2(\1)", code).replace("vec2(wc)", "Vec2(wc)")
    with tempfile.TemporaryDirectory() as tmp:
        cpp, exe = Path(tmp, "seeds.cpp"), Path(tmp, "seeds.exe")
        cpp.write_text(HEAD + code + TAIL, encoding="utf8")
        subprocess.run([*compiler("CXX", "g++"), "-std=c++17", "-O2", str(cpp), "-o", str(exe)], check=True)
        out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout
    return {w[0]: [float(x) for x in w[1:]] for w in map(str.split, out.splitlines())}


def leaves(falling: Path) -> list[float]:
    particles = (ROOT / "runtime/remaster/remaster_particles.c").read_text(encoding="utf8")
    text = FALL.replace("CLOCK_FADE", function(particles, "remaster_particles_clock_fade")).replace("FALLING", falling.resolve().as_posix())
    with tempfile.TemporaryDirectory() as tmp:
        c, exe = Path(tmp, "leaves.c"), Path(tmp, "leaves.exe")
        c.write_text(text, encoding="utf8")
        subprocess.run([*compiler("CC", "gcc"), "-std=gnu11", "-O2", "-I", str(ROOT / "runtime"), str(c), "-o", str(exe), "-lm"], check=True)
        out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout
    return [float(x) for x in out.split()[1:]]


def option(name: str, default: Path) -> Path:
    return Path(sys.argv[sys.argv.index(name) + 1]) if name in sys.argv else default


def main() -> None:
    r = measure(option("--shader", SHADER).read_text(encoding="utf8"))
    fall = leaves(option("--falling", ROOT / "runtime/nvn/vulkan/falling.inc"))
    steady = {k: r.pop(k) for k in list(r) if k.startswith("steady-")}
    if "--print" in sys.argv:
        print("scene    on screen  bright  tallest px  nearest m  ink")
        for k, v in r.items():
            print(f"{k:8} {v[0]:9.2f} {v[1]:7.2f} {v[2]:11.1f} {v[3]:10.2f} {v[4]:6.1f}")
        print("\nframe by frame      jumps   pops  backwards  seen")
        for k, v in steady.items():
            print(f"{k[7:]:16} {v[0]:8.0f} {v[1]:6.0f} {v[2]:10.0f} {v[3]:9.0f}")
        print(f"falling leaves: jumps {fall[0]:.0f}, sliding on the ground {fall[1]:.0f}, backwards {fall[2]:.0f} of {fall[3]:.0f}; size at the clock's wrap {fall[4]:.4f}")
        return
    day, night, village = r["day30"], r["night"], r["village"]
    assert 3 <= day[0] <= 12, f"{day[0]} seeds on screen in the Fieldlands by day (48 before the cut)"
    assert day[2] <= 50, f"a seed is {day[2]} pixels tall"
    assert day[3] >= 4.5, f"a seed is {day[3]} m from the camera"
    assert night[0] < day[0] / 2 and 0 < village[0] < day[0]
    for fps in ("day45", "day60"):
        assert abs(r[fps][0] - day[0]) < .02 * day[0], f"{fps}: {r[fps][0]} seeds, {day[0]} at 30 fps"
    assert 1.6 < r["double"][0] / day[0] < 2.4 and .25 < r["half"][0] / day[0] < .75, "the slider scales the count"
    assert r["off"][0] == r["storm"][0] == 0
    for k, v in steady.items():
        assert v[3] > 1000, f"{k}: nothing to see"
        assert v[0] == v[1] == v[2] == 0, f"{k}: {v[0]:.0f} jumps, {v[1]:.0f} pops, {v[2]:.0f} steps back"
    assert fall[3] > 1000 and fall[0] == fall[1] == fall[2] == 0 and fall[4] < .001, f"falling leaves: {fall}"
    print(f"Dandelion seeds: {day[0]:.1f} on screen by day, {night[0]:.1f} at night, at most {day[2]:.0f} pixels tall")


if __name__ == "__main__":
    main()
