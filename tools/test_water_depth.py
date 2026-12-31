"""Sweep a sloped depth texture across texel centres using the painted water shader."""
from array import array
from pathlib import Path

import moderngl


def main():
    root = Path(__file__).resolve().parents[1]
    source = (root / "runtime/remaster/shaders/water.frag.glsl").read_text()
    start = source.index("vec4 gatherBed(")
    end = source.index("\n}", source.index("float bankSample(", start)) + 2
    ctx = moderngl.create_standalone_context(require=430)
    shader = ctx.compute_shader("""#version 430
        layout(local_size_x=1) in;
        layout(binding=0) uniform sampler2D sceneDepth;
        layout(std430, binding=0) buffer Result { float errors[]; };
    """ + source[start:end] + """
        void main() {
            uint i = gl_GlobalInvocationID.x;
            float delta = (float(i)-128.) / 32768.;
            vec2 centre = vec2(83.5, 59.5);
            vec2 invSize = 1./vec2(textureSize(sceneDepth,0));
            vec2 axes[3] = vec2[3](vec2(1,0),vec2(0,1),vec2(1,1));
            for (int j=0; j<3; ++j) {
                vec2 p = centre + delta*axes[j];
                float depth = bankSample(p,invSize);
                errors[3*i+j] = abs(depth-dot(p-.5,vec2(1,2)));
            }
        }
    """)
    # Odd dimensions exercise normalized coordinates with inexact reciprocals.
    ramp = array("f", (x + 2*y for y in range(137) for x in range(251)))
    texture = ctx.texture((251, 137), 1, ramp.tobytes(), dtype="f4")
    texture.use(0)
    result = ctx.buffer(reserve=257 * 3 * 4)
    result.bind_to_storage_buffer(0)
    shader.run(257)
    ctx.memory_barrier()
    errors = array("f", result.read())
    if not all(error < .0001 for error in errors):
        raise AssertionError(f"Water depth changed neighbours, worst error {max(errors)}")
    print(f"Water depth passed {len(errors)} samples, worst error {max(errors)} texels")


if __name__ == "__main__":
    main()
