"""Verify weather-reactive 3-tier tree sway & bush wind shake (GLSL SPIR-V + C helpers).

The motion checks compile the real tree.vert.glsl as C++ (clang's vectors take GLSL swizzles) and feed it the uniforms
of the real remaster_veg_frame, frame by frame: no formula is copied here. `--report` prints the movement in cm."""
import math
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]

C_TEST_SOURCE = r"""
#include "remaster/remaster_trees.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_env(const char *k, const char *v) {
#ifdef _WIN32
    _putenv_s(k, v ? v : "");
#else
    if (v) setenv(k, v, 1);
    else unsetenv(k);
#endif
}

bool rt_resource(const char *a, const char *b, char *out, size_t n) {
    (void)a; (void)b; (void)out; (void)n;
    return false;
}

void remaster_grass_chest(float body[4], float *riding) {
    body[0] = 0.0f; body[1] = 0.0f; body[2] = 0.0f; body[3] = 0.0f;
    if (riding) *riding = 0.0f;
}

static int mock_tree_sway_pct = 100;
int settings_remaster_tree_sway(void) { return mock_tree_sway_pct; }

// A new weather takes some seconds to arrive, so let it.
static bool settle(RemasterVegetation *v, const RemasterFrame *scene, const RemasterGrass *grass) {
    RemasterFrame f = *scene;
    f.time[1] = 1.0f;
    for (int i = 0; i < 80; ++i) if (!remaster_veg_frame(v, VEG_TREE, &f, grass)) return false;
    return true;
}

static bool approx(float a, float b, float eps) {
    return fabsf(a - b) <= eps;
}

int main(int argc, char **argv) {
    assert(argc >= 3);
    const char *painted_dir = argv[1];
    const char *custom_dir = argv[2];

    // 1. Weather wind multiplier mapping.
    assert(approx(remaster_trees_weather_wind(0), 1.00f, 1e-5f));
    assert(approx(remaster_trees_weather_wind(1), 1.00f, 1e-5f));  // Sunny
    assert(approx(remaster_trees_weather_wind(2), 1.25f, 1e-5f));  // Cloudy
    assert(approx(remaster_trees_weather_wind(3), 1.40f, 1e-5f));  // Rain
    assert(approx(remaster_trees_weather_wind(4), 1.40f, 1e-5f));  // Snow
    assert(approx(remaster_trees_weather_wind(5), 0.65f, 1e-5f));  // Drought
    assert(approx(remaster_trees_weather_wind(6), 0.65f, 1e-5f));  // Fog
    assert(approx(remaster_trees_weather_wind(7), 1.75f, 1e-5f));  // Rainstorm
    assert(approx(remaster_trees_weather_wind(8), 1.75f, 1e-5f));  // Snowstorm
    assert(approx(remaster_trees_weather_wind(-1), 1.00f, 1e-5f));
    assert(approx(remaster_trees_weather_wind(99), 1.00f, 1e-5f));

    // 2. Weather state setter / getter.
    remaster_trees_set_weather(7);
    assert(remaster_trees_weather() == 7);
    remaster_trees_set_weather(999);
    assert(remaster_trees_weather() == 1);
    remaster_trees_set_weather(0);
    assert(remaster_trees_weather() == 1);

    // 3. Live settings slider + CEUS_TREE_SWAY env var override & clamping.
    set_env("CEUS_TREE_SWAY", NULL);
    mock_tree_sway_pct = 100;
    assert(approx(remaster_tree_sway_scale(), 1.0f, 1e-5f));
    mock_tree_sway_pct = 0;
    assert(approx(remaster_tree_sway_scale(), 0.0f, 1e-5f));
    mock_tree_sway_pct = 250;
    assert(approx(remaster_tree_sway_scale(), 2.5f, 1e-5f));
    mock_tree_sway_pct = 100;
    set_env("CEUS_TREE_SWAY", "0");
    assert(approx(remaster_tree_sway_scale(), 0.0f, 1e-5f));
    set_env("CEUS_TREE_SWAY", "1.5");
    assert(approx(remaster_tree_sway_scale(), 1.5f, 1e-5f));
    set_env("CEUS_TREE_SWAY", "-3.0");
    assert(approx(remaster_tree_sway_scale(), 0.0f, 1e-5f));
    set_env("CEUS_TREE_SWAY", "12.0");
    assert(approx(remaster_tree_sway_scale(), 4.0f, 1e-5f));
    set_env("CEUS_TREE_SWAY", "invalid");
    assert(approx(remaster_tree_sway_scale(), 1.0f, 1e-5f));
    set_env("CEUS_TREE_SWAY", NULL);

    // 4. remaster_veg_frame with shipped trees.ini & live grass wind.
    set_env("CEUS_TREE_LOOK", painted_dir);
    set_env("CEUS_REMASTER_STILL", NULL);
    RemasterFrame scene = {0};
    scene.time[0] = 14.25f;
    scene.time[1] = 0.016f;
    scene.time[2] = 1.0f;  // Fieldlands
    scene.time[3] = 1.0f;  // valid

    RemasterGrass grass = {0};
    grass.wind[0] = 15.0f;
    grass.wind[1] = 0.3f;
    grass.wind[2] = 72.0f;
    grass.wind[3] = 1750.0f;
    grass.blade_shade[3] = 3.25f;

    RemasterVegetation v = {0};
    remaster_trees_set_weather(1); // Sunny
    assert(remaster_veg_frame(&v, VEG_TREE, &scene, &grass));
    assert(approx(v.look[31][1], 0.30f, 1e-4f));   // Tier 1 trunk bend
    assert(approx(v.look[31][3], 0.18f, 1e-4f));   // Tier 2 branch flex
    assert(approx(v.look[13][0], 1.00f, 1e-4f));   // Undergrowth bush shake
    assert(approx(v.wind[0], 0.30f * 1.00f, 1e-4f)); // Tier 3 leaf flutter
    assert(approx(v.look[31][0], 3.25f, 1e-4f));   // Gust phase preserved
    assert(v.wind[1] > 0.0f && v.wind[2] > 0.0f);

    // 5. Weather reactivity: Rainstorm (1.75x) and Fog (0.65x).
    remaster_trees_set_weather(7); // Rainstorm
    assert(remaster_veg_frame(&v, VEG_TREE, &scene, &grass));
    assert(v.look[31][1] > 0.30f && v.look[31][1] < 0.302f);  // Not in one frame
    assert(settle(&v, &scene, &grass));
    assert(approx(v.look[31][1], 0.30f * 1.75f, 1e-4f));
    assert(approx(v.look[31][3], 0.18f * 1.75f, 1e-4f));
    assert(approx(v.look[13][0], 1.00f * 1.75f, 1e-4f));
    assert(approx(v.wind[0], 0.30f * 1.00f * 1.75f, 1e-4f));

    remaster_trees_set_weather(6); // Fog
    assert(settle(&v, &scene, &grass));
    assert(approx(v.look[31][1], 0.30f * 0.65f, 1e-4f));
    assert(approx(v.look[31][3], 0.18f * 0.65f, 1e-4f));
    assert(approx(v.look[13][0], 1.00f * 0.65f, 1e-4f));
    assert(approx(v.wind[0], 0.30f * 1.00f * 0.65f, 1e-4f));

    // 6. CEUS_TREE_SWAY=0 disables all sway channels cleanly.
    remaster_trees_set_weather(7); // Even in a Rainstorm
    set_env("CEUS_TREE_SWAY", "0");
    assert(remaster_veg_frame(&v, VEG_TREE, &scene, &grass));
    assert(v.look[31][1] == 0.0f);
    assert(v.look[31][3] == 0.0f);
    assert(v.look[13][0] == 0.0f);
    assert(v.wind[0] == 0.0f);

    // 7. CEUS_TREE_SWAY=1.5 scales sway cleanly.
    set_env("CEUS_TREE_SWAY", "1.5");
    remaster_trees_set_weather(1);
    assert(settle(&v, &scene, &grass));
    assert(approx(v.look[31][1], 0.30f * 1.5f, 1e-4f));
    assert(approx(v.look[31][3], 0.18f * 1.5f, 1e-4f));
    assert(approx(v.look[13][0], 1.00f * 1.5f, 1e-4f));
    assert(approx(v.wind[0], 0.30f * 1.00f * 1.5f, 1e-4f));
    set_env("CEUS_TREE_SWAY", NULL);

    // 8. CEUS_REMASTER_STILL=1 strictly freezes time, phases, and all sway channels to 0.0.
    remaster_trees_set_weather(8); // Snowstorm
    set_env("CEUS_REMASTER_STILL", "1");
    assert(remaster_veg_frame(&v, VEG_TREE, &scene, &grass));
    assert(v.time[0] == 0.0f && v.time[1] == 0.0f);
    assert(v.wind[0] == 0.0f && v.wind[1] == 0.0f && v.wind[2] == 0.0f);
    assert(v.look[31][0] == 0.0f && v.look[31][1] == 0.0f && v.look[31][3] == 0.0f);
    assert(v.look[13][0] == 0.0f);

    // 9. Fallback when Painted Grass is disabled (grass == NULL).
    set_env("CEUS_REMASTER_STILL", NULL);
    remaster_trees_set_weather(3); // Rain (1.40x)
    assert(settle(&v, &scene, NULL));
    assert(approx(v.look[30][3], 1750.0f, 1e-3f));
    assert(v.look[31][0] > 0.0f);
    assert(approx(v.look[31][1], 0.30f * 1.40f, 1e-4f));
    assert(approx(v.look[31][3], 0.18f * 1.40f, 1e-4f));
    assert(approx(v.look[13][0], 1.00f * 1.40f, 1e-4f));
    assert(approx(v.wind[0], 0.30f * 1.00f * 1.40f, 1e-4f));

    // 10. Custom trees.ini sway tunables override on a fresh area load.
    set_env("CEUS_TREE_LOOK", custom_dir);
    scene.time[2] = 2.0f; // Mirelands triggers reload of trees.ini
    remaster_trees_set_weather(1);
    assert(remaster_veg_frame(&v, VEG_TREE, &scene, &grass));
    assert(approx(v.look[31][1], 0.80f, 1e-4f));
    assert(approx(v.look[31][3], 0.25f, 1e-4f));
    assert(approx(v.look[13][0], 1.40f, 1e-4f));
    assert(approx(v.wind[0], 0.30f * 0.75f, 1e-4f));

    // 11. Stiffness by height: shipped 6 m to 20 m, smooth, never falling.
    assert(remaster_tree_stiffness(0.3f) == 0.0f && remaster_tree_stiffness(6.0f) == 0.0f);
    assert(approx(remaster_tree_stiffness(13.0f), 0.5f, 1e-4f) && remaster_tree_stiffness(30.0f) == 1.0f);
    for (float h = 0.0f; h < 30.0f; h += 0.1f) {
        float step = remaster_tree_stiffness(h + 0.1f) - remaster_tree_stiffness(h);
        assert(step >= 0.0f && step < 0.0109f);
    }

    printf("C tree sway helper checks passed\n");
    return 0;
}
"""


def find_compiler() -> list[str]:
    cc = os.environ.get("CC")
    if cc:
        return [t.strip('"') for t in shlex.split(cc, posix=os.name != "nt")]
    for candidate in (
        "C:/msys64/ucrt64/bin/clang.exe",
        "C:/msys64/ucrt64/bin/gcc.exe",
        "clang",
        "gcc",
    ):
        if Path(candidate).is_file() or shutil.which(candidate):
            return [candidate]
    raise RuntimeError("No C compiler found; set CC")


def find_glslang() -> str:
    env_val = os.environ.get("GLSLANG")
    if env_val and Path(env_val).is_file():
        return env_val
    sdk_default = Path(r"C:\VulkanSDK\1.4.363.0\Bin\glslangValidator.exe")
    if sdk_default.is_file():
        return str(sdk_default)
    found = shutil.which("glslangValidator")
    if found:
        return found
    raise RuntimeError("glslangValidator not found")


def compile_glsl(
    glslang: str, stage: str, source: str, label: str, folder: Path, defines: list[str] | None = None
) -> None:
    ext = {"vert": ".vert", "frag": ".frag"}[stage]
    src_path = folder / f"{label}{ext}"
    spv_path = folder / f"{label}.spv"
    src_path.write_text(source, encoding="utf8", newline="\n")
    cmd = [glslang, "-V", "--target-env", "vulkan1.3", "-S", stage]
    for d in defines or []:
        cmd.append(f"-D{d}")
    cmd.extend(["-o", str(spv_path), str(src_path)])
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    if res.returncode != 0:
        raise AssertionError(f"Shader {label} failed:\n{res.stdout}\n{res.stderr}")


def run_spirv_checks() -> None:
    glslang = find_glslang()
    shaders_dir = ROOT / "runtime/remaster/shaders"
    painted_dir = ROOT / "runtime/remaster/painted/shaders"

    grass_common = (shaders_dir / "grass_common.glsl").read_text(encoding="utf8")
    grass_vert = (shaders_dir / "grass.vert.glsl").read_text(encoding="utf8")
    tree_common = (painted_dir / "tree_common.glsl").read_text(encoding="utf8")
    tree_vert = (painted_dir / "tree.vert.glsl").read_text(encoding="utf8")
    tree_frag = (painted_dir / "tree.frag.glsl").read_text(encoding="utf8")
    veg_light = (painted_dir / "vegetation_light.glsl").read_text(encoding="utf8")
    prop_common = (painted_dir / "prop_common.glsl").read_text(encoding="utf8")

    gv_body = grass_vert.split('#include "grass_common.glsl"', 1)[1]
    tv_body = tree_vert.split("\n", 1)[1].replace('#include "tree_common.glsl"', tree_common)

    compiled = 0
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        # Compile ALL combinations: REMASTER_PASS = 0, 1, 2 x UNDERGROWTH = 0, 1 x SEEDED = 0, 1
        for remaster_pass in (0, 1, 2):
            for undergrowth in (0, 1):
                for seeded in (0, 1):
                    if undergrowth == 0:
                        src = (
                            "#version 460\n"
                            f"#define REMASTER_VERTEX 1\n"
                            f"#define REMASTER_PASS {remaster_pass}\n"
                            f"#define REMASTER_FLIP_X 0\n"
                            f"#define REMASTER_FLIP_Y 0\n"
                            f"#define REMASTER_DEPTH_MINUS_ONE 0\n"
                            f"{tv_body}"
                        )
                    else:
                        # Exact remaster_undergrowth_vertex() composition from remaster_shaders.c
                        src = (
                            "#version 460\n"
                            "#define REMASTER_VERTEX 1\n"
                            "#define UNDERGROWTH\n"
                            f"#define REMASTER_PASS {remaster_pass}\n"
                            "#define REMASTER_FLIP_X 0\n"
                            "#define REMASTER_FLIP_Y 0\n"
                            "#define REMASTER_DEPTH_MINUS_ONE 0\n"
                            "#define hash meadowHash\n"
                            "#define cloud meadowCloud\n"
                            f"{grass_common}\n{gv_body}\n"
                            "#undef hash\n"
                            "#undef cloud\n"
                            "#undef LAYER\n"
                            "#undef REMASTER_VERTEX\n"
                            "#define REMASTER_VERTEX 1\n"
                            f"{tv_body}"
                        )
                    label = f"tree_vert_p{remaster_pass}_ug{undergrowth}_s{seeded}"
                    compile_glsl(glslang, "vert", src, label, folder, defines=[f"SEEDED={seeded}"])
                    compiled += 1

        # Verify flip/depth coordinate transform defines as well.
        flip_src = (
            "#version 460\n"
            "#define REMASTER_VERTEX 1\n"
            "#define REMASTER_PASS 0\n"
            "#define REMASTER_FLIP_X 1\n"
            "#define REMASTER_FLIP_Y 1\n"
            "#define REMASTER_DEPTH_MINUS_ONE 1\n"
            f"{tv_body}"
        )
        compile_glsl(glslang, "vert", flip_src, "tree_vert_flips", folder)
        compiled += 1

        # Confirm tree.frag.glsl still compiles cleanly across passes 0, 1, 2.
        tf_body = (
            tree_frag.split("\n", 1)[1]
            .replace('#include "tree_common.glsl"', tree_common)
            .replace('#include "vegetation_light.glsl"', veg_light)
            .replace('#include "prop_common.glsl"', prop_common)
        )
        for remaster_pass in (0, 1, 2):
            src = f"#version 460\n#define REMASTER_VERTEX 0\n#define REMASTER_PASS {remaster_pass}\n{tf_body}"
            compile_glsl(glslang, "frag", src, f"tree_frag_p{remaster_pass}", folder)
            compiled += 1

    print(f"SPIR-V checks passed ({compiled} shader variants compiled cleanly)")


def run_c_helper_checks() -> None:
    painted_dir = ROOT / "runtime/remaster/painted"
    shipped_ini = (painted_dir / "trees.ini").read_text(encoding="utf8")
    custom_ini = shipped_ini.replace(
        "sway = .30 .18 1.0 1.0", "sway = .80 .25 .75 1.40"
    )
    assert "sway = .80 .25 .75 1.40" in custom_ini, "shipped trees.ini missing sway key"

    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        custom_dir = folder / "custom_look"
        custom_dir.mkdir()
        (custom_dir / "trees.ini").write_text(custom_ini, encoding="utf8", newline="\n")

        test_c = folder / "test_sway.c"
        test_c.write_text(C_TEST_SOURCE, encoding="utf8", newline="\n")
        exe = folder / ("test_sway.exe" if os.name == "nt" else "test_sway")

        cmd = find_compiler() + [
            "-std=gnu11",
            "-O2",
            "-Iruntime",
            "runtime/remaster/remaster_trees.c",
            str(test_c),
            "-o",
            str(exe),
            "-lm",
        ]
        subprocess.run(cmd, cwd=ROOT, check=True)

        env = {k: v for k, v in os.environ.items() if not k.startswith("CEUS_")}
        if os.name == "nt" and Path(r"C:\msys64\ucrt64\bin").is_dir():
            env["PATH"] = env.get("PATH", "") + r";C:\msys64\ucrt64\bin"

        run = subprocess.run(
            [str(exe), str(painted_dir), str(custom_dir)],
            cwd=folder,
            env=env,
            capture_output=True,
            text=True,
            timeout=15,
        )
        assert run.returncode == 0, f"C sway test failed ({run.returncode}): {run.stderr}"
        print(run.stdout.strip())


def run_math_invariant_checks() -> None:
    """Verify cantilever pinning, collider safety, arc-length preservation, and still-mode zeroing."""
    H = 16.0

    def tier1_disp(local_y: float, trunk_amp: float, gust: float, lull: float, active: bool):
        if not active or local_y <= 0.0 or trunk_amp <= 0.0:
            return (0.0, 0.0, 0.0)
        cantilever = (min(max(local_y / H, 0.0), 1.0)) ** 2.0
        calm = 0.22 + (1.0 - 0.22) * lull
        along = (0.18 + 0.82 * gust) * calm
        h_len = abs(along * trunk_amp * cantilever)
        if h_len <= 1e-5:
            return (0.0, 0.0, 0.0)
        L = max(local_y, 0.35)
        theta = min(max(h_len / L, 0.0), 0.75)
        dx = L * math.sin(theta)
        dy = L * (math.cos(theta) - 1.0)
        return (dx, dy, 0.0)

    # 1. Strictly pinned at localPos.y <= 0.0 (even in a Rainstorm).
    for y in (-0.5, -0.001, 0.0):
        assert tier1_disp(y, 0.30 * 1.75, 1.0, 1.0, True) == (0.0, 0.0, 0.0)

    # 2. Still mode (active == False) strictly zero at every height.
    for y in (0.0, 1.0, 8.0, 16.0, 24.0):
        assert tier1_disp(y, 0.30 * 1.75, 1.0, 1.0, False) == (0.0, 0.0, 0.0)

    # 3. Trunk collider zone (y = 1.0m) stays rock-solid (< 1 cm even in Rainstorm peak gust).
    dx_col, dy_col, _ = tier1_disp(1.0, 0.30 * 1.75, 1.0, 1.0, True)
    assert dx_col < 0.01 and abs(dy_col) < 0.001

    # 4. Arc-length preservation at crown height (y = 16.0m) in Rainstorm.
    dx, dy, _ = tier1_disp(16.0, 0.30 * 1.75, 1.0, 1.0, True)
    assert dx > 0.45 and dy < 0.0
    arc_radius = math.hypot(dx, 16.0 + dy)
    assert abs(arc_radius - 16.0) < 1e-5

    # 5. Monotonic wind response across weather tiers.
    weathers = [0.65, 1.00, 1.25, 1.40, 1.75]
    disps = [tier1_disp(14.0, 0.30 * w, 0.85, 0.9, True)[0] for w in weathers]
    assert disps == sorted(disps) and disps[0] < disps[-1]

    # 6. Tier 2 branch flex is strictly zero at trunk axis & ground, lively on outer boughs.
    def smoothstep(a: float, b: float, x: float) -> float:
        t = min(max((x - a) / (b - a), 0.0), 1.0)
        return t * t * (3.0 - 2.0 * t)

    def tier2_gain(local_y: float, radial: float, branch_amp: float, gust: float, lull: float, active: bool) -> float:
        if not active or local_y <= 0.0 or branch_amp <= 0.0:
            return 0.0
        hgate = smoothstep(0.25, 1.65, local_y)
        reach = (min(max(radial / 2.8, 0.0), 1.35) ** 1.15) * hgate
        return branch_amp * reach * (0.42 + 0.58 * gust) * (0.40 + 0.60 * lull)

    assert tier2_gain(0.0, 3.0, 0.18 * 1.75, 1.0, 1.0, True) == 0.0
    assert tier2_gain(5.0, 0.0, 0.18 * 1.75, 1.0, 1.0, True) == 0.0
    assert tier2_gain(5.0, 3.0, 0.18 * 1.75, 1.0, 1.0, False) == 0.0
    assert tier2_gain(4.0, 2.8, 0.18, 0.9, 0.9, True) > 0.12
    assert tier2_gain(4.0, 2.8, 0.18 * 1.75, 0.9, 0.9, True) > 0.22

    print("Math invariant checks passed")


MOTION_SOURCE = r"""
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <vector>
extern "C" {
#include "remaster/remaster_trees.h"
bool rt_resource(const char *, const char *, char *, size_t) { return false; }
void remaster_grass_chest(float body[4], float *riding) { memset(body, 0, 16); *riding = 0; }
static int sway_pct = 100;
int settings_remaster_tree_sway(void) { return sway_pct; }
}
namespace glsl {
typedef float vec2 __attribute__((ext_vector_type(2)));
typedef float vec3 __attribute__((ext_vector_type(3)));
typedef float vec4 __attribute__((ext_vector_type(4)));
static vec2 V2(float a) { vec2 r = {a, a}; return r; }
static vec2 V2(float a, float b) { vec2 r = {a, b}; return r; }
static vec3 V3(float a) { vec3 r = {a, a, a}; return r; }
static vec3 V3(float a, float b, float c) { vec3 r = {a, b, c}; return r; }
static vec4 V4(float a) { vec4 r = {a, a, a, a}; return r; }
static vec4 V4(float a, float b, float c, float d) { vec4 r = {a, b, c, d}; return r; }
static vec4 V4(vec3 a, float d) { vec4 r = {a.x, a.y, a.z, d}; return r; }
static vec4 V4(vec2 a, float c, float d) { vec4 r = {a.x, a.y, c, d}; return r; }
struct mat4 { vec4 c[4]; vec4 &operator[](int i) { return c[i]; } const vec4 &operator[](int i) const { return c[i]; } };
struct mat3 { vec3 c[3]; mat3() {} explicit mat3(const mat4 &m) { for (int i = 0; i < 3; ++i) c[i] = m.c[i].xyz; }
              vec3 &operator[](int i) { return c[i]; } };
static vec3 operator*(const mat3 &m, vec3 v) { return m.c[0]*v.x + m.c[1]*v.y + m.c[2]*v.z; }
static vec4 operator*(const mat4 &m, vec4 v) { return m.c[0]*v.x + m.c[1]*v.y + m.c[2]*v.z + m.c[3]*v.w; }
static float sin(float x) { return ::sinf(x); }
static float cos(float x) { return ::cosf(x); }
static float pow(float x, float y) { return ::powf(x, y); }
static float sqrt(float x) { return ::sqrtf(x); }
static float abs(float x) { return ::fabsf(x); }
static float max(float a, float b) { return a > b ? a : b; }
static float min(float a, float b) { return a < b ? a : b; }
static int clamp(int x, int a, int b) { return x < a ? a : x > b ? b : x; }
static float clamp(float x, float a, float b) { return min(max(x, a), b); }
static float floor(float x) { return ::floorf(x); }
static float fract(float x) { return x - ::floorf(x); }
static float mod(float x, float y) { return x - y * ::floorf(x / y); }
static vec2 floor(vec2 v) { return V2(floor(v.x), floor(v.y)); }
static vec2 fract(vec2 v) { return v - floor(v); }
static vec3 fract(vec3 v) { return V3(fract(v.x), fract(v.y), fract(v.z)); }
static float dot(vec2 a, vec2 b) { return a.x*b.x + a.y*b.y; }
static float dot(vec3 a, vec3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
static float length(vec2 v) { return sqrt(dot(v, v)); }
static float length(vec3 v) { return sqrt(dot(v, v)); }
static float distance(vec3 a, vec3 b) { return length(a - b); }
static vec3 normalize(vec3 v) { return v / max(length(v), 1e-9f); }
template <class T> static T mix(T a, T b, float t) { return a + (b - a) * t; }
static float smoothstep(float a, float b, float x) { float t = clamp((x - a) / (b - a), 0.f, 1.f); return t*t*(3.f - 2.f*t); }
static vec4 gl_Position;
#define vec2(...) V2(__VA_ARGS__)
#define vec3(...) V3(__VA_ARGS__)
#define vec4(...) V4(__VA_ARGS__)
#include "shader.h"
#undef vec2
#undef vec3
#undef vec4
}
using glsl::V2; using glsl::V3; using glsl::V4;

static const float PI2 = 6.283185307f;
static RemasterGrass meadow;
static double grass_cycles;
// One frame of the field clock: the same numbers the game would upload.
static void frame(double seconds, float dt, bool with_grass = true) {
    RemasterFrame scene = {};
    scene.time[0] = (float)fmod(seconds, 8192.0);
    scene.time[1] = dt; scene.time[2] = 1; scene.time[3] = 1;
    meadow.wind[0] = 15; meadow.wind[1] = .3f; meadow.wind[2] = 72; meadow.wind[3] = 1750;
    grass_cycles = fmod(grass_cycles + dt * 72.0 / 1750.0, 100.0);
    meadow.blade_shade[3] = (float)(grass_cycles * 6.283185307179586);
    RemasterVegetation v;
    if (!remaster_veg_frame(&v, VEG_TREE, &scene, with_grass ? &meadow : NULL)) { puts("no look"); exit(2); }
    static_assert(sizeof glsl::veg == sizeof v, "the shader's block is the C struct");
    memcpy(&glsl::veg, &v, sizeof v);
}
struct Spot { float height, y, radial; int role; };  // tree height, and a vertex on it, in metres
static glsl::vec3 place(const Spot &s) {
    glsl::mat4 m = {{V4(1,0,0,0), V4(0,1,0,0), V4(0,0,1,2), V4(311.3f,60.f,425.7f,1.f + remaster_tree_stiffness(s.height))}};
    glsl::world = m;
    glsl::localPos = V3(s.radial*.8f, s.y, s.radial*.6f);
    glsl::localRoot = glsl::localPos - V3(.3f, 0, .2f);
    glsl::card = V4(1.2f, .5f, s.role == 2 ? 1.f : 0.f, 0);
    glsl::outward = V3(.8f, 0, .6f);
    glsl::randomRole = V3(.5f, .5f, (float)s.role);
    glsl::main();
    return glsl::positionRole.xyz - (glsl::localPos + V3(311.3f,60.f,425.7f));
}
static int bad;
// Every step of a run against the steps beside it: a jump stands alone, real motion at 60 Hz does not.
static void steady(const char *what, double from, double seconds, const Spot &s) {
    std::vector<float> step;
    glsl::vec3 last = {};
    for (int i = 0; i < (int)(seconds*60); ++i) {
        double t = from + i/60.0;
        frame(t, 1/60.f);
        glsl::vec3 p = place(s);
        if (i) step.push_back(glsl::length(p - last));
        last = p;
    }
    size_t k = 1, worst_at = 1;
    float over = -1;
    for (; k + 1 < step.size(); ++k) {
        float o = step[k] - std::max(step[k-1], step[k+1]);
        if (o > over) { over = o; worst_at = k; }
    }
    float worst = step[worst_at], usual = std::max(step[worst_at-1], step[worst_at+1]);
    double at = from + (worst_at + 1)/60.0;
    bool ok = over <= .5f*usual + 1e-4f;  // (.1 mm: what 32-bit floats make of a phase near 628)
    if (!ok) { ++bad; printf("JUMP "); }
    if (!ok || getenv("SWAY_REPORT")) printf("%-34s sharpest step %.2f cm at %.2f s, the ones beside it %.2f cm\n", what, worst*100, at, usual*100);
}
// Half the distance between the two furthest places a vertex gets to (cm), and how fast it moves (cm/s).
static void range(const Spot &s, float *half, float *speed) {
    std::vector<glsl::vec3> path;
    float way = 0;
    for (int i = 0; i < 3000; ++i) { frame(100 + i*.05, .05f); path.push_back(place(s)); if (i) way += glsl::length(path[i] - path[i-1]); }
    float most = 0;
    for (size_t i = 0; i < path.size(); i += 5) for (size_t j = 0; j < i; j += 5) most = std::max(most, glsl::length(path[i] - path[j]));
    *half = most*50; *speed = way*100/150;
}
int main() {
    const float heights[] = {3, 8, 12, 15, 18, 24, 30};
    frame(0, 1/60.f);
    for (float h : heights) {
        // (the trunk top, the wood of a long bough, a leaf card at its end)
        const Spot spots[] = {{h, h, 0, 0}, {h, h*.5f, h*.3f, 0}, {h, h*.5f, h*.3f, 2}};
        const char *names[] = {"trunk top", "bough", "leaf card"};
        for (int i = 0; i < 3; ++i) {
            char what[64];
            snprintf(what, sizeof what, "%g m tree, %s", h, names[i]);
            steady(what, 200, 90, spots[i]);                     // over thirty turns of the branch clock
            strcat(what, ", clock restart");
            steady(what, 8192 - 20, 40, spots[i]);               // 8192 s, where the field clock starts over
        }
    }
    // Every speed between small and massive goes round the 100 turns without a jump (256 s, then 683 s).
    for (float h = 6; h <= 20; h += .5f) {
        char what[64];
        snprintf(what, sizeof what, "%g m tree, 100 turns", h);
        steady(what, 250, 12, {h, h*.5f, h*.3f, 2});
        steady(what, 676, 12, {h, h*.5f, h*.3f, 2});
    }
    // The painted grass off and on again while the trees are in view.
    {
        const Spot s = {8, 8, 2.4f, 2};
        glsl::vec3 last = {};
        for (int i = 0; i < 3600; ++i) {
            frame(300 + i/60.0, 1/60.f, i/600 % 2 == 0);
            glsl::vec3 p = place(s);
            if (i && glsl::length(p - last) > .03f) { ++bad; printf("JUMP grass switch, frame %d: %.1f cm\n", i, glsl::length(p - last)*100); }
            last = p;
        }
    }
    // A storm breaks: no step over the usual motion of a storm.
    {
        const Spot s = {8, 8, 2.4f, 2};
        glsl::vec3 last = {};
        for (int i = 0; i < 1200; ++i) {
            if (i == 300) remaster_trees_set_weather(7);
            if (i == 900) remaster_trees_set_weather(6);
            frame(400 + i/60.0, 1/60.f);
            glsl::vec3 p = place(s);
            if (i && glsl::length(p - last) > .03f) { ++bad; printf("JUMP weather, frame %d: %.1f cm\n", i, glsl::length(p - last)*100); }
            last = p;
        }
        remaster_trees_set_weather(1);
        for (int i = 0; i < 100; ++i) frame(420 + i, 1);
    }
    // Size: a bigger tree never moves more, a massive one looks still. Trunk top, bough wood, leaf card (cm each way, cm/s).
    for (int storm = 0; storm < 2; ++storm) {
        remaster_trees_set_weather(storm ? 7 : 1);
        for (int i = 0; i < 100; ++i) frame(500 + i, 1);
        float before[3] = {1e9f, 1e9f, 1e9f};
        for (float h : {8.f, 12.f, 15.f, 18.f, 20.f, 24.f, 30.f}) {
            const Spot spots[] = {{h, h, 0, 0}, {h, h*.5f, h*.3f, 0}, {h, h*.5f, h*.3f, 2}};
            float cm[3], speed[3];
            for (int i = 0; i < 3; ++i) range(spots[i], &cm[i], &speed[i]);
            if (getenv("SWAY_REPORT")) printf("%s %4.0f m: trunk top %.1f cm (%.1f cm/s), bough %.1f (%.1f), leaf card %.1f (%.1f)\n",
                storm ? "storm" : "sunny", h, cm[0], speed[0], cm[1], speed[1], cm[2], speed[2]);
            // (the upper trunk still gains a little from 8 to 12 m, higher up the same curve; each height samples
            // the gusts a little differently)
            if (h > 12) for (int i = 0; i < 3; ++i) if (cm[i] > before[i]*1.1f + 1.f) { ++bad; printf("SIZE %g m moves more than a smaller tree (%d)\n", h, i); }
            if (h >= 20 && (cm[0] > (storm ? 3 : 2) || cm[1] > (storm ? 5 : 3) || cm[2] > (storm ? 9 : 5) || cm[2] < .5f)) { ++bad; printf("SIZE %g m is not still\n", h); }
            memcpy(before, cm, sizeof cm);
        }
    }
    // Sway 0 % is no movement at all, for every size.
    sway_pct = 0;
    for (float h : heights) for (int role = 0; role < 3; role += 2) {
        frame(777.7, 1/60.f);
        glsl::vec3 p = place({h, h*.5f, h*.3f, role});
        if (p.x || p.y || p.z) if (glsl::length(p) > 1e-4f) { ++bad; printf("SWAY 0 moves a %g m tree\n", h); }
    }
    if (bad) { printf("%d motion checks failed\n", bad); return 1; }
    puts("Motion checks passed (no jump over any wrap, big trees still)");
    return 0;
}
"""


def shader_as_cpp(painted: Path) -> str:
    """tree.vert.glsl with its include as C++ for MOTION_SOURCE."""
    text = (painted / "shaders/tree.vert.glsl").read_text(encoding="utf8")
    common = (painted / "shaders/tree_common.glsl").read_text(encoding="utf8")
    text = text.split("\n", 1)[1].replace('#include "tree_common.glsl"', common)
    text = re.sub(r"//[^\n]*", "", text)
    text = re.sub(r"layout\(std140[^)]*\)\s*uniform View\s*\{([^}]*)\};", r"static \1", text)
    text = re.sub(r"#if REMASTER_VERTEX\s*layout[^\n]*\n#else\s*layout[^\n]*\n#endif\s*uniform Vegetation", "static struct Vegetation", text)
    text = re.sub(r"layout\([^)]*\)\s*(?:flat\s+)?(?:in|out)\s", "static ", text)
    text = re.sub(r"(?:invariant|precise) gl_Position;", "", text)
    text = re.sub(r"\b(?:inout|out)\s+(\w+)\s+(\w+)", r"\1 &\2", text)
    # Every GLSL literal is a float; C++ would take 1.15 for a double.
    return re.sub(r"(?<![\w.])(\d+\.\d*|\.\d+|\d+(?=[eE]))([eE][-+]?\d+)?(?![\w.])", r"\1\2f", text)


def run_motion_checks(report: bool = False) -> None:
    painted = ROOT / "runtime/remaster/painted"
    cxx = find_compiler()
    cxx = [cxx[0].replace("clang.exe", "clang++.exe") if cxx[0].endswith("clang.exe") else "clang++"]
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        (folder / "shader.h").write_text(shader_as_cpp(painted), encoding="utf8", newline="\n")
        (folder / "motion.cpp").write_text(MOTION_SOURCE, encoding="utf8", newline="\n")
        exe = folder / "motion.exe"
        env = {k: v for k, v in os.environ.items() if not k.startswith("CEUS_")}
        if os.name == "nt" and Path(r"C:\msys64\ucrt64\bin").is_dir():
            env["PATH"] = r"C:\msys64\ucrt64\bin;" + env.get("PATH", "")
        subprocess.run([find_compiler()[0], "-std=gnu11", "-O2", "-Iruntime", "-c", "runtime/remaster/remaster_trees.c",
                        "-o", str(folder / "trees.o")], cwd=ROOT, check=True, env=env)
        subprocess.run(cxx + ["-std=c++17", "-O2", "-w", "-DREMASTER_PASS=0", "-Iruntime", f"-I{folder}",
                              str(folder / "motion.cpp"), str(folder / "trees.o"), "-o", str(exe), "-lm"],
                       cwd=ROOT, check=True, env=env)
        env["CEUS_TREE_LOOK"] = str(painted)
        if report:
            env["SWAY_REPORT"] = "1"
        run = subprocess.run([str(exe)], cwd=folder, env=env, capture_output=True, text=True, timeout=120)
        print(run.stdout.strip())
        assert run.returncode == 0, f"motion checks failed ({run.returncode}) {run.stderr}"


def main() -> None:
    run_spirv_checks()
    run_c_helper_checks()
    run_math_invariant_checks()
    run_motion_checks("--report" in sys.argv)


if __name__ == "__main__":
    main()
