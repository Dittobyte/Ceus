#version 460
#include "original.glsl"
#include "grass_common.glsl"

// The same material slot can be a path in another area. Accept only known pairs.
float grassCoverage(int area) {
#if REMASTER_VARIANT == 165
    if (area < 1 || area > 3) return 0.;
#elif REMASTER_VARIANT == 161 || REMASTER_VARIANT == 157
    if (area != 6) return 0.;
#else
    return 0.;
#endif
    if (textureSize(t1, 0).z < 2) return 0.;
    vec4 scale = rscale[2];
    vec2 size = max(vec2(1), floor(vec2(textureSize(t1, 0).xy) * scale.zw / scale.xy + .5));
    vec2 uv = uvs((v0.xy * (size - 1.) + .5) / size, scale);
    vec4 first = texture(t1, vec3(uv, 0.));
    vec4 second = texture(t1, vec3(uv, 1.));
    float total = dot(first + second, vec4(1.));
    if (total <= 0.) return 0.;
#if REMASTER_VARIANT == 165
    if (area == 2) return (first.a + second.r) / total;
    if (area == 3) return first.b / total;
#elif REMASTER_VARIANT == 161
    return (first.g + first.b) / total;
#endif
    return (first.b + first.a) / total;
}

#if REMASTER_LEAF
layout(set = 1, binding = 25) uniform sampler2D grassLeaf;
#else
// Three tapered strokes share one stem. Vary the size and soften the dark strokes.
float leafFan(vec2 grid, float cells, float blur) {
    vec2 id = mod(floor(grid), cells);
    float h = hash(id);
    vec2 dir = vec2(cos(6.2831853*h), sin(6.2831853*h));
    vec2 d = fract(grid) - .5 - .36*(vec2(hash(id+23.), hash(id+51.))-.5);
    vec2 q = vec2(dot(d, dir), dot(d, vec2(-dir.y, dir.x)));
    q /= .35 + .65*hash(id+29.);
    q.y += .23;
    vec3 t = q.y * vec3(2.25, 1.8, 2.55);
    vec3 offset = q.x + q.y*vec3(.57, -.04, -.68);
    vec3 width = vec3(.19, .22, .18) * (.5 - abs(t-.5));
    vec3 stroke = 1. - smoothstep(-blur, blur, abs(offset)-width);
    vec3 tone = vec3(hash(id+87.)-.5) + .13*smoothstep(vec3(-blur), vec3(blur), offset)*2. - .13;
    float value = dot(stroke, tone*vec3(.8, 1., .67));
    return value * (value < 0. ? .45 : 1.) * (.2 + .8*h*h);
}

float leafTile(vec2 cm, float footprint) {
    float detail = 1. - smoothstep(1., 6., footprint);
    if (detail == 0. || grass.debug.z < .5) return .5;
    vec2 grid = cm / 400.;
    grid += .014*sin(6.2831853*(grid.yx*3. + grid*2.));
    float blur = clamp(footprint / 45., .035, .14);
    float density = smoothstep(-1.5, .8, sin(18.84956*grid.x) + sin(25.13274*grid.y));
    float fans = leafFan(grid*11., 11., blur)
               + leafFan(vec2(-grid.y, grid.x)*17. + vec2(8.5, 3.5), 17., blur);
    return clamp(.5 + .5*detail*density*fans, .3, .85);
}
#endif

void main() {
    vec2 cm = v1.xz * 100.;
#if REMASTER_LEAF
    vec2 uv = v1.xz / 4.;
    vec2 dx = dFdx(uv), dy = dFdy(uv);
#else
    float footprint = max(length(dFdx(cm)), length(dFdy(cm)));
#endif
    float coverage = grassCoverage(int(grass.time.z));
    originalGround();
    int mode = int(grass.debug.x);
    if (mode == 4) {
        c1.rgb = vec3(1., .28, .015);
        return;
    }
    if (mode == 1 || grass.time.w == 0. || grass.sunny.w > .5) return;
    float mask = smoothstep(.15, .95, coverage);
    if (mask <= 0.) return;
#if REMASTER_LEAF
    float leaf = pow(textureGrad(grassLeaf, uv, dx, dy).r, 2.2);
    leaf = mix(leaf, .47, .5*smoothstep(20., 60., distance(v1.xyz, grass.eye.xyz)));
#else
    float leaf = LAYER(1) ? leafTile(cm, footprint) : .5;
#endif
    // Only the shadow comparison view changes a material flag.
    if (!LAYER(6) && mask > .5) {
        uint flags = uint(c1.a * 255. + .5);
        c1.a = float(flags & ~2u) / 255.;
    }
    c1.rgb = mix(c1.rgb, groundColour(meadow(false), cm, leaf), mask);
}
