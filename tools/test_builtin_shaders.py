"""Exercise the Vulkan built-in shader dispatcher without starting the game."""
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

from test_remaster_light import find_compiler

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "runtime/nvn/vulkan"
REMASTER = ROOT / "runtime/remaster"


def function(path, signature):
    source = path.read_text(encoding="utf8")
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def shader_names():
    # Scan literals so forwarded arguments, post_pass_ex and both arms of
    # conditional expressions are covered as well as direct calls.
    names = {"light_sun.frag", "light_look.frag", "clear.vert", "clear.frag.none", "gfast_merge.comp"}
    for path in VK.rglob("*"):
        if path.suffix not in (".c", ".inc"):
            continue
        source = path.read_text(encoding="utf8")
        if path == VK / "shaders.c":
            source = source.replace(function(path, "static const char *builtin_src("), "")
        names.update(re.findall(r'"([\w.-]+\.(?:vert|frag|comp)(?:\.\w+)?)"', source))
    names.update(f"clear.frag.{kind}{i}" for kind in "fiu" for i in range(8))
    return sorted(names)


PREAMBLE = r"""
#include "screen_filter.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
enum { STAGE_VERTEX, STAGE_FRAGMENT, STAGE_COMPUTE };
const char smaa_hlsl_src[] = "";
static FILE *open_shader(const char *file) { (void)file; return NULL; }
static const struct { const char *name, *text; } files[] = {
#include "lights.inc"
    {NULL, NULL}
};
static const char *live[sizeof files / sizeof files[0]];
"""

CHECK = r"""
int main(int argc, char **argv) {
    int failed = 0;
    for (int i = 1; i < argc; i++) {
        const char *name = argv[i];
        int stage = -1;
        const char *src = builtin_src(name, &stage);
        int expected = strstr(name, ".vert") ? STAGE_VERTEX :
                       strstr(name, ".comp") ? STAGE_COMPUTE : STAGE_FRAGMENT;
        if (!src || !strstr(src, "void main") || stage != expected) {
            fprintf(stderr, "Missing or invalid built-in shader: %s\n", name);
            failed = 1;
        } else if (!strncmp(name, "light_", 6)) {
            const char *light = remaster_light_source(name);
            if (!light || strcmp(src, light) || !strstr(src, "#version")) {
                fprintf(stderr, "Wrong remaster light source: %s\n", name);
                failed = 1;
            }
        } else if (!strncmp(name, "clear.frag.", 11)) {
            char output[64];
            char k = name[11];
            snprintf(output, sizeof output, "location = %s) out %svec4", name + 12,
                     k == 'i' ? "i" : k == 'u' ? "u" : "");
            if (k == 'n' ? strstr(src, "out ") != NULL : !strstr(src, output)) {
                fprintf(stderr, "Wrong clear output: %s\n", name);
                failed = 1;
            }
        }
    }
    return failed;
}
"""


def main():
    names = shader_names()
    remaster = REMASTER / "remaster_shaders.c"
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        # Mirror the embedded file table with just the lighting sources.
        lights = sorted((REMASTER / "shaders").glob("light_*.glsl"))
        (folder / "lights.inc").write_text("".join(
            '{"%s", %s},\n' % (p.name, json.dumps(p.read_text(encoding="utf8"))) for p in lights
        ), encoding="utf8")
        source = folder / "builtin.c"
        source.write_text("\n".join([
            PREAMBLE,
            function(remaster, "static const char *lookup("),
            function(remaster, "const char *remaster_light_source("),
            function(VK / "shaders.c", "static const char *builtin_src("),
            CHECK,
        ]), encoding="utf8")
        exe = folder / ("builtin.exe" if os.name == "nt" else "builtin")
        subprocess.run(find_compiler() + ["-std=gnu11", "-I", str(VK.parent), str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe), *names], check=True)
    print(f"Verified {len(names)} Vulkan built-in shaders")


if __name__ == "__main__":
    main()
