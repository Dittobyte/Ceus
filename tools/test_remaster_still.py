"""Verify CEUS_REMASTER_STILL composed-still mode and compile all remaster GLSL shaders."""
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
WATER_VARIANTS = [48, 112, 118, 120, 124, 230, 248, 254, 308, 316, 382]

C_TEST_SOURCE = r"""
#include "remaster/remaster.h"
#include "remaster/remaster_grass.h"
#include "settings.h"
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
bool settings_remaster_water(void) { return true; }
bool settings_remaster_grass(void) { return true; }
bool settings_remaster_grass_universal(void) { return true; }
bool settings_remaster_trees(void) { return true; }
bool settings_remaster_flowers(void) { return true; }
bool settings_remaster_ground(void) { return true; }
int settings_remaster_particles(void) { return 100; }
bool settings_remaster_light(void) { return true; }
bool settings_remaster_sun_shafts(void) { return true; }
int settings_water_vibrance(void) { return 100; }
GrassSettings settings_grass(void) {
    return (GrassSettings){.colour = 0, .vibrance = 100, .wind = 0.3f, .speed = 72.f,
                           .gust = 1750.f, .distance = 32.f, .height = 100, .ground = true};
}

int main(void) {
    // 1. Default off behavior for remaster_still().
    set_env("CEUS_REMASTER_STILL", NULL);
    assert(!remaster_still());
    set_env("CEUS_REMASTER_STILL", "0");
    assert(!remaster_still());
    set_env("CEUS_REMASTER_STILL", "1");
    assert(remaster_still());

    // 2. Water config: default mode preserves time & rings, blends between areas.
    set_env("CEUS_REMASTER_STILL", NULL);
    RemasterFrame f = {0};
    f.time[0] = 12.5f;
    f.time[1] = 0.033f;
    f.time[2] = 1.0f;
    f.time[3] = 1.0f;
    f.ring[0][0] = 10.0f; f.ring[0][1] = 20.0f; f.ring[0][2] = 12.0f; f.ring[0][3] = 1.6f;
    remaster_config_fill(&f, 1);
    assert(fabsf(f.time[0] - 12.5f) < 1e-5f);
    assert(fabsf(f.time[1] - 0.033f) < 1e-5f);
    assert(fabsf(f.ring[0][3] - 1.6f) < 1e-5f);

    // 3. Water config: CEUS_REMASTER_STILL=1 freezes time at t = 0, zeroes rings, snaps area palette.
    set_env("CEUS_REMASTER_STILL", "1");
    RemasterFrame still_f = {0};
    still_f.time[0] = 42.0f;
    still_f.time[1] = 0.05f;
    still_f.time[2] = 2.0f;
    still_f.time[3] = 1.0f;
    still_f.ring[0][0] = 5.0f; still_f.ring[0][1] = 6.0f; still_f.ring[0][2] = 41.5f; still_f.ring[0][3] = 1.2f;
    remaster_config_fill(&still_f, 2); // Mirelands
    assert(still_f.time[0] == 0.0f);
    assert(still_f.time[1] == 0.0f);
    for (int i = 0; i < REMASTER_RINGS; i++) {
        for (int j = 0; j < 4; j++) assert(still_f.ring[i][j] == 0.0f);
    }
    // Verify palette snapped to Mirelands (half_depth == 0.40) immediately without waiting on dt.
    assert(fabsf(still_f.look[0] - 0.40f) < 1e-3f);

    // 4. Grass config: default mode advances wind phase; CEUS_REMASTER_STILL=1 freezes time and wind phase at 0.
    set_env("CEUS_REMASTER_STILL", NULL);
    RemasterGrass g = {0};
    g.time[0] = 10.0f;
    g.time[1] = 0.5f;
    g.time[2] = 1.0f;
    g.time[3] = 1.0f;
    remaster_grass_config_fill(&g, 1);
    assert(g.blade_shade[3] > 0.0f);

    set_env("CEUS_REMASTER_STILL", "1");
    RemasterGrass still_g = {0};
    still_g.time[0] = 99.0f;
    still_g.time[1] = 0.5f;
    still_g.time[2] = 5.0f;
    still_g.time[3] = 1.0f;
    remaster_grass_config_fill(&still_g, 5);
    assert(still_g.time[0] == 0.0f);
    assert(still_g.time[1] == 0.0f);
    assert(still_g.blade_shade[3] == 0.0f);
    // Repeated call stays deterministic at 0.
    still_g.time[0] = 123.0f;
    still_g.time[1] = 0.5f;
    remaster_grass_config_fill(&still_g, 5);
    assert(still_g.time[0] == 0.0f);
    assert(still_g.time[1] == 0.0f);
    assert(still_g.blade_shade[3] == 0.0f);

    printf("C composed-still runtime checks passed\n");
    return 0;
}
"""


def find_compiler() -> list[str]:
    cc = os.environ.get("CC")
    if cc:
        return [t.strip('"') for t in shlex.split(cc, posix=os.name != "nt")]
    for candidate in ("C:/msys64/ucrt64/bin/clang.exe", "clang", "gcc"):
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


def run_c_runtime_checks() -> None:
    areas = (ROOT / "runtime/remaster/areas.ini").read_text(encoding="utf8")
    grass_ini = (ROOT / "runtime/remaster/grass.ini").read_text(encoding="utf8")
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        exe = folder / ("still_test.exe" if os.name == "nt" else "still_test")
        data_c = folder / "data.c"
        data_c.write_text(
            "const char remaster_areas[] = " + json.dumps(areas) + ";\n"
            "const char remaster_grass_ini[] = " + json.dumps(grass_ini) + ";\n",
            encoding="utf8",
        )
        test_c = folder / "test_still.c"
        test_c.write_text(C_TEST_SOURCE, encoding="utf8")
        cmd = find_compiler() + [
            "-std=gnu11",
            "-Iruntime",
            "runtime/remaster/remaster_config.c",
            "runtime/remaster/remaster_grass_config.c",
            str(data_c),
            str(test_c),
            "-o",
            str(exe),
            "-lm",
        ]
        subprocess.run(cmd, cwd=ROOT, check=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith("CEUS_")}
        if os.name == "nt" and Path(r"C:\msys64\ucrt64\bin").is_dir():
            env["PATH"] = env.get("PATH", "") + r";C:\msys64\ucrt64\bin"
        run = subprocess.run([str(exe)], cwd=folder, env=env, capture_output=True, text=True, timeout=15)
        assert run.returncode == 0, f"C test failed ({run.returncode}): {run.stderr}"
        print(run.stdout.strip())


def compile_glsl(glslang: str, stage: str, source: str, label: str, folder: Path, defines: list[str] | None = None) -> None:
    ext = {"vert": ".vert", "frag": ".frag"}[stage]
    src_path = folder / f"{label}{ext}"
    spv_path = folder / f"{label}.spv"
    src_path.write_text(source, encoding="utf8")
    cmd = [glslang, "-V", "--target-env", "vulkan1.3", "-S", stage]
    for d in defines or []:
        cmd.append(f"-D{d}")
    cmd.extend(["-o", str(spv_path), str(src_path)])
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    if res.returncode != 0:
        raise AssertionError(f"Shader {label} failed:\n{res.stdout}\n{res.stderr}")


def expand_after_version(text: str, prefix: str, includes: dict[str, str]) -> str:
    assert text.startswith("#version "), "Shader must start with #version"
    head, body = text.split("\n", 1)
    for tag, replacement in includes.items():
        body = body.replace(tag, replacement)
    return f"{head}\n{prefix}{body}"


def run_shader_compilation_checks() -> None:
    glslang = find_glslang()
    shaders_dir = ROOT / "runtime/remaster/shaders"
    painted_dir = ROOT / "runtime/remaster/painted/shaders"

    common = (shaders_dir / "common.glsl").read_text(encoding="utf8")
    water_src = (shaders_dir / "water.frag.glsl").read_text(encoding="utf8")
    grass_common = (shaders_dir / "grass_common.glsl").read_text(encoding="utf8")
    grass_vert = (shaders_dir / "grass.vert.glsl").read_text(encoding="utf8")
    grass_frag = (shaders_dir / "grass.frag.glsl").read_text(encoding="utf8")
    light_common = (shaders_dir / "light_common.glsl").read_text(encoding="utf8")
    light_sun = (shaders_dir / "light_sun.frag.glsl").read_text(encoding="utf8")
    light_look = (shaders_dir / "light_look.frag.glsl").read_text(encoding="utf8")
    particles_vert = (shaders_dir / "particles.vert.glsl").read_text(encoding="utf8")
    particles_frag = (shaders_dir / "particles.frag.glsl").read_text(encoding="utf8")
    falling_ink = (shaders_dir / "falling_ink.glsl").read_text(encoding="utf8")
    tree_common = (painted_dir / "tree_common.glsl").read_text(encoding="utf8")
    veg_light = (painted_dir / "vegetation_light.glsl").read_text(encoding="utf8")
    prop_common = (painted_dir / "prop_common.glsl").read_text(encoding="utf8")
    tree_vert = (painted_dir / "tree.vert.glsl").read_text(encoding="utf8")
    tree_frag = (painted_dir / "tree.frag.glsl").read_text(encoding="utf8")

    compiled = 0
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)

        # 1. All 11 water variants, both normal and WATER_FAST.
        for variant in WATER_VARIANTS:
            for fast in (False, True):
                prefix = f"#define REMASTER_VARIANT {variant}\n"
                if fast:
                    prefix += "#define WATER_FAST\n"
                src = expand_after_version(water_src, prefix, {'#include "common.glsl"': common})
                tag = f"water_{variant}_{'fast' if fast else 'full'}"
                compile_glsl(glslang, "frag", src, tag, folder)
                compiled += 1

        # 2. Grass vertex & fragment variants.
        for kind in (1, 2):
            for depth in (0, 1):
                prefix = (
                    f"#define REMASTER_VARIANT 71\n#define REMASTER_VERTEX 1\n"
                    f"#define REMASTER_DEPTH {depth}\n#define REMASTER_KIND {kind}\n"
                    f"#define REMASTER_TUFTS 3\n#define REMASTER_FLIP_X 0\n"
                    f"#define REMASTER_FLIP_Y 0\n#define REMASTER_DEPTH_MINUS_ONE 0\n"
                    f"#define REMASTER_LEAF 1\n"
                )
                src = expand_after_version(grass_vert, prefix, {'#include "grass_common.glsl"': grass_common})
                compile_glsl(glslang, "vert", src, f"grass_k{kind}_d{depth}", folder)
                compiled += 1
        for depth in (0, 1):
            src = expand_after_version(
                grass_frag, f"#define REMASTER_DEPTH {depth}\n", {'#include "grass_common.glsl"': grass_common}
            )
            compile_glsl(glslang, "frag", src, f"grass_frag_d{depth}", folder)
            compiled += 1

        # 3. Painted light passes.
        for name, text in (("light_sun", light_sun), ("light_look", light_look)):
            src = text.replace('#include "light_common.glsl"', light_common)
            compile_glsl(glslang, "frag", src, name, folder)
            compiled += 1

        # 4. Particles vertex & fragment.
        compile_glsl(glslang, "vert", particles_vert, "particles_vert", folder)
        compiled += 1
        pfrag = particles_frag.replace('#include "falling_ink.glsl"', falling_ink).replace(
            "#extension GL_GOOGLE_include_directive : enable", ""
        )
        compile_glsl(glslang, "frag", pfrag, "particles_frag", folder)
        compiled += 1

        # 5. Painted tree vertex & fragment passes (plus undergrowth vertex composition).
        for p in (0, 1):
            prefix = (
                f"#define REMASTER_VERTEX 1\n#define REMASTER_PASS {p}\n"
                f"#define REMASTER_FLIP_X 0\n#define REMASTER_FLIP_Y 0\n#define REMASTER_DEPTH_MINUS_ONE 0\n"
            )
            src = expand_after_version(tree_vert, prefix, {'#include "tree_common.glsl"': tree_common})
            compile_glsl(glslang, "vert", src, f"tree_vert_p{p}", folder)
            compiled += 1

        # Undergrowth vertex composition (mirrors remaster_undergrowth_vertex).
        gv_body = grass_vert.split('#include "grass_common.glsl"', 1)[1]
        tv_body = tree_vert.split("\n", 1)[1].replace('#include "tree_common.glsl"', tree_common)
        undergrowth_src = (
            "#version 460\n#define REMASTER_VERTEX 1\n#define UNDERGROWTH\n"
            "#define REMASTER_PASS 0\n#define REMASTER_FLIP_X 0\n#define REMASTER_FLIP_Y 0\n"
            "#define REMASTER_DEPTH_MINUS_ONE 0\n"
            "#define hash meadowHash\n#define cloud meadowCloud\n"
            f"{grass_common}\n{gv_body}\n"
            "#undef hash\n#undef cloud\n#undef LAYER\n#undef REMASTER_VERTEX\n"
            "#define REMASTER_VERTEX 1\n"
            f"{tv_body}"
        )
        compile_glsl(glslang, "vert", undergrowth_src, "undergrowth_vert", folder)
        compiled += 1

        for p in (0, 1, 2):
            prefix = f"#define REMASTER_VERTEX 0\n#define REMASTER_PASS {p}\n"
            src = expand_after_version(
                tree_frag,
                prefix,
                {
                    '#include "tree_common.glsl"': tree_common,
                    '#include "vegetation_light.glsl"': veg_light,
                    '#include "prop_common.glsl"': prop_common,
                },
            )
            compile_glsl(glslang, "frag", src, f"tree_frag_p{p}", folder)
            compiled += 1

    print(f"All {compiled} remaster GLSL shader variants compiled cleanly with glslangValidator")


def main() -> None:
    run_c_runtime_checks()
    run_shader_compilation_checks()


if __name__ == "__main__":
    main()
