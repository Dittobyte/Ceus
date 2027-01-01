# Vulkan built-in shader test

Run this from the repository root after adding or removing Vulkan passes.
It catches missing built-ins such as `light_sun.frag` before the renderer requests them.

```sh
python tools/test_builtin_shaders.py
```

Use Python 3 and Clang or GCC with GNU C11 support. The test takes no arguments.
Set `CC` to override compiler discovery. A successful run currently prints

```text
Verified 44 Vulkan built-in shaders
```

The count changes as passes change. A failed lookup prints the shader name and
exits with a nonzero status.

The test scans shader name literals in Vulkan C and include files, then runs
the actual `builtin_src` function in a temporary C program. It checks stages,
entry points, the remaster lighting sources, and clear outputs for all eight
color targets plus the depth-only case. Add explicit cases for new names
assembled at runtime, as the test does for indexed clears.

The program uses the checked-in light files and a stub for the SMAA library.
It does not check package contents, compile GLSL, or run Vulkan. Run
`python tools/test_remaster_light.py` to compile the lighting shaders to SPIR-V
and check the lighting math.
