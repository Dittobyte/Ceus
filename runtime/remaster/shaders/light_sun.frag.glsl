#include "light_common.glsl"
layout(set = 0, binding = 0) uniform sampler2D lit;
layout(set = 0, binding = 1) uniform sampler2D albedo;
layout(set = 0, binding = 2) uniform sampler2D sceneDepth;

// How much brighter than its own paint a surface is lit: about .6 x the sky light in shade, more in the sun
float share(ivec2 p) {
    vec3 paint = texelFetch(albedo, p, 0).rgb;
    float r = dot(texelFetch(lit, p, 0).rgb, vec3(1)) / max(dot(paint, vec3(1)), .015);
    return clamp((r - pc.range.x) * pc.range.y, 0., 1.);
}

// r: sun share, g: character, b: metres (-1: sky), a: sun-shaft emitter (1: sky gap, 0: near/mid occluder)
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy), last = textureSize(sceneDepth, 0) - 1;
    float depth = texelFetch(sceneDepth, p, 0).r;
    if (isSky(depth)) { colour = vec4(1, 0, -1, 1); return; }
    float metres = distance(world(gl_FragCoord.xy / vec2(last + 1), depth), pc.eye.xyz);
    float flag = texelFetch(albedo, p, 0).a;
    // The neighbours on the same surface (the depths are nearly equal): calms the paint's fine grain
    float v = share(p), w = 1.;
    const ivec2 side[4] = ivec2[](ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1), ivec2(0, -1));
    for (int i = 0; i < 4; i++) {
        ivec2 q = clamp(p + side[i], ivec2(0), last);
        float near = step(abs(texelFetch(sceneDepth, q, 0).r - depth), abs(1. - depth) * .016);
        v += near * share(q);
        w += near;
    }
    float sun_val = v / w;
    float is_char = step(.501, flag);
    float emitter = (1. - is_char) * smoothstep(90., 260., metres) * .45 * sun_val;
    colour = vec4(sun_val, is_char, metres, emitter);
}
