#version 450
// The painted light's two passes (nvn/vulkan/light.inc). Same layout as its push constants.
layout(push_constant) uniform Light {
    vec4 m0, m1, m2, m3;    // clip space to world
    vec4 eye;               // w: painted light strength, 0..1
    vec4 sun;               // towards the sun; w: 0 noon .. 1 dusk
    vec4 range;             // sun pass: shade, 1/(sun-shade); look pass: sun_uv.xy, haze, debug_view + shafts*0.45
    vec4 fog;               // the game's own fog colour (display space); w: 0 clear .. 1 rain
} pc;
layout(location = 0) out vec4 colour;

vec3 world(vec2 uv, float depth) {
    vec4 p = (uv.x * 2. - 1.) * pc.m0 + (1. - uv.y * 2.) * pc.m1 + depth * pc.m2 + pc.m3;
    return p.xyz / p.w;
}
bool isSky(float depth) { return depth >= .999999 || depth <= 1e-7; }
