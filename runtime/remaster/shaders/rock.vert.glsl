#version 460
#include "original.glsl"

layout(location = 1) out vec4 v1;

void main() {
    originalRockVert();
    vec3 wpos = vec3(
        a0.x * as_f(cb6[0][0]) + a0.y * as_f(cb6[1][0]) + a0.z * as_f(cb6[2][0]) + as_f(cb6[3][0]),
        a0.x * as_f(cb6[0][1]) + a0.y * as_f(cb6[1][1]) + a0.z * as_f(cb6[2][1]) + as_f(cb6[3][1]),
        a0.x * as_f(cb6[0][2]) + a0.y * as_f(cb6[1][2]) + a0.z * as_f(cb6[2][2]) + as_f(cb6[3][2])
    );
    vec2 objXZ = floor(vec2(as_f(cb6[3][0]), as_f(cb6[3][2])) + 0.5);
    float rockHash = fract(sin(dot(objXZ, vec2(12.9898, 78.233))) * 43758.5453);
    v1 = vec4(wpos, rockHash);
}
