"""Run the shared colour functions and the ground wrapper on synthetic terrain."""
from array import array
from pathlib import Path

import moderngl

SHADERS = Path(__file__).resolve().parents[1] / 'runtime/remaster/shaders'
COMMON = (SHADERS / 'grass_common.glsl').read_text().replace('set = 1, ', '')
GROUND_COMMON = (SHADERS / 'ground_common.glsl').read_text()
GROUND = (SHADERS / 'ground.frag.glsl').read_text()
VERT = """#version 430
out vec4 v0, v1;
void main() {
    vec2 uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    v0 = vec4(uv, 0., 0.);
    v1 = vec4(uv.x*32.-16., 0., uv.y*32.-16., 1.);
    gl_Position = vec4(uv*2.-1., 0., 1.);
}
"""
ORIGINAL = """
in vec4 v0, v1;
layout(location = 0) out vec4 c1;
uniform sampler2DArray t1;
vec4 rscale[3] = vec4[3](vec4(1), vec4(1), vec4(1));
vec2 uvs(vec2 uv, vec4 scale) { return uv; }
void originalGround() { c1 = vec4(.2, .1, .08, 66./255.); }
"""
CHECK = """
void main() {
    paint();
    vec2 p = v1.xz*100.;
    Meadow m = meadow(false);
    vec3 blade = bladeColour(m, p, 0., 0.);
    vec3 base = groundColour(m, p, 1./2.17);
    vec3 sun = vec3(1.27, .86, .62), sky = vec3(.135, .122, .25);
    float shadow = v0.x;
    vec3 diff = meadowLight(base, sun, sky, shadow) - meadowLight(blade, sun, sky, shadow);
    float grey = .5;
#if REMASTER_LEAF
    grey = mix(pow(160./255., 2.2), .47, .5*smoothstep(20., 60., length(v1.xyz)));
#endif
    vec3 expected = mix(vec3(.2, .1, .08), groundColour(m, p, grey), expectedMask);
    float alpha = (!LAYER(6) && expectedMask > .5) ? 64./255. : 66./255.;
    c1 = vec4(abs(diff) + abs(c1.rgb - expected), abs(c1.a - alpha));
}
"""


def run():
    ctx = moderngl.create_standalone_context(require=430)
    frame = ctx.simple_framebuffer((64, 64), components=4, dtype='f4')
    frame.use()
    values = array('f', [0.] * (78 * 4))
    values[3] = 1
    values[16:19] = array('f', [.056, .279, .100])
    values[20:23] = array('f', [.230, .773, .151])
    values[35] = 1.0  # tall_sunny.w = bend amplitude
    values[39] = 1.0  # tall_blade.w = translucency strength
    block = ctx.buffer(values)
    block.bind_to_uniform_block(24)
    weights = ctx.texture_array((1, 1, 2), 4, dtype='f4')
    weights.use(0)
    leaf = ctx.texture((1, 1), 1, bytes([160]))
    leaf.use(1)
    for variant, areas in [(165, {1: [2, 3], 2: [3, 4], 3: [2], 4: [4]}),
                           (161, {6: [1, 2]}), (157, {6: [2, 3]})]:
        for use_leaf in (0, 1):
            src = GROUND.replace('set = 1, binding = 25', 'binding = 1')
            src = src.replace('#version 460', f'#version 430\n#define REMASTER_LEAF {use_leaf}\n#define REMASTER_VARIANT {variant}')
            src = src.replace('#include "original.glsl"', ORIGINAL)
            src = src.replace('#include "grass_common.glsl"', COMMON)
            src = src.replace('#include "ground_common.glsl"', GROUND_COMMON)
            src = src.replace('void main()', 'uniform float expectedMask;\nvoid paint()') + CHECK
            program = ctx.program(vertex_shader=VERT, fragment_shader=src)
            vao = ctx.vertex_array(program, [])
            for area in range(7):
                for slot in range(10):
                    values[2] = area
                    # Disable the tip tint. Low quality uses the mean leaf value.
                    values[76 * 4 + 1] = (2 if slot % 2 else 0) + (64 if use_leaf else 0)
                    block.write(values)
                    selected = areas.get(area, [])
                    channels = array('f', [int(i == slot) for i in range(8)])
                    mask = float(slot in selected)
                    # Slot 8 leaves all weights zero. Slot 9 tests a mixed path edge.
                    if slot == 9 and selected:
                        channels[selected[0]], channels[7] = .28, .52
                        mask = .15625
                    weights.write(channels)
                    program['expectedMask'].value = mask
                    vao.render(vertices=3)
                    error = max(array('f', frame.read(components=4, dtype='f4')))
                    assert error < 1e-5, (variant, area, slot, error)
            # An original-ground request must preserve colour and flags even
            # with a full grass weight and the shadow comparison layer off.
            values[2] = next(iter(areas))
            values[23] = 1
            values[76 * 4 + 1] = 2
            block.write(values)
            weights.write(array('f', [int(i == areas[values[2]][0]) for i in range(8)]))
            program['expectedMask'].value = 0
            vao.render(vertices=3)
            assert max(array('f', frame.read(components=4, dtype='f4'))) < 1e-5
            values[23] = 0
    print('426 terrain cases passed, including lit base colour and material alpha')


if __name__ == '__main__':
    run()
