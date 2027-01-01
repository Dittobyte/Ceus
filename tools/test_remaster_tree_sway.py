"""Verify weather-reactive 3-tier tree sway & bush wind shake (GLSL SPIR-V + C helpers)."""
import math
import os
from pathlib import Path
import shlex
import shutil
import subprocess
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
    assert(approx(v.look[31][1], 0.30f * 1.75f, 1e-4f));
    assert(approx(v.look[31][3], 0.18f * 1.75f, 1e-4f));
    assert(approx(v.look[13][0], 1.00f * 1.75f, 1e-4f));
    assert(approx(v.wind[0], 0.30f * 1.00f * 1.75f, 1e-4f));

    remaster_trees_set_weather(6); // Fog
    assert(remaster_veg_frame(&v, VEG_TREE, &scene, &grass));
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
    assert(remaster_veg_frame(&v, VEG_TREE, &scene, &grass));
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
    assert(remaster_veg_frame(&v, VEG_TREE, &scene, NULL));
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


def main() -> None:
    run_spirv_checks()
    run_c_helper_checks()
    run_math_invariant_checks()


if __name__ == "__main__":
    main()
