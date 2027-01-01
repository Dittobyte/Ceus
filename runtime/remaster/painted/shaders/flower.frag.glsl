#version 460
#ifndef REMASTER_PASS
#define REMASTER_PASS 0
#endif
#include "vegetation_light.glsl"

layout(std140, set = 0, binding = 24) uniform Vegetation {
    vec4 time, eye, body, sunDir, sun, sky, fog, wind, debug;
    vec4 deep[8], middle[8], bright[8], wood[8], look[32];
} veg;

layout(set = 1, binding = 25) uniform sampler2D atlas;

layout(location = 0) in vec4 vWorldTip;
layout(location = 1) in vec4 vNormalSub;
layout(location = 2) in vec4 vUvShade;
layout(location = 3) flat in vec4 vPetalBase;
layout(location = 4) flat in vec4 vPetalTip;

#if REMASTER_PASS == 1
layout(std140, set = 1, binding = 3) uniform Scene { uvec4 scene[80]; };
layout(std140, set = 1, binding = 6) uniform ObjectData { uvec4 objectData[16]; };
layout(location = 1) out uvec4 shadowId;
#elif REMASTER_PASS == 0
layout(std140, set = 1, binding = 6) uniform ObjectData { uvec4 objectData[16]; };
layout(location = 0) out vec4 emission;
layout(location = 1) out vec4 albedo;
layout(location = 2) out vec4 normal;
layout(location = 3) out vec4 objectId;
layout(location = 4) out vec4 extra;
#endif

vec3 packNormal(vec3 n) {
    vec2 oct = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z <= 0.0) oct = (1.0 - abs(oct.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(oct, vec2(0.0)));
    uvec2 bits = uvec2(roundEven((oct + 1.0) * 2047.0));
    return vec3(bits.x >> 4, ((bits.x & 15u) << 4) | (bits.y >> 8), bits.y & 255u) / 255.0;
}

vec3 centerPigment(int centerId) {
    if (centerId == 1) return vec3(0.44, 0.24, 0.04); // deep amber
    if (centerId == 2) return vec3(0.64, 0.56, 0.30); // warm cream pollen
    if (centerId == 3) return vec3(0.56, 0.42, 0.14); // soft ochre
    return vec3(0.66, 0.47, 0.09);                    // warm gold
}

void main() {
    float subPart = vNormalSub.w;
    vec4 tex = texture(atlas, vUvShade.xy);

    // Alpha cutout on petals so low-poly silhouettes read as soft painted petals.
    if (subPart > 0.5 && subPart < 1.5 && tex.a < 0.32) discard;

#if REMASTER_PASS == 1
    uint group = scene[73].w != 0u ? scene[73].w : objectData[5].x;
    shadowId = uvec4(group == 2u || group == 3u ? group : 255u, 0u, 0u, 0u);
#elif REMASTER_PASS == 0
    vec3 p = vWorldTip.xyz;
    float tip = vWorldTip.w;
    vec3 n = normalize(vNormalSub.xyz);
    float shade = vUvShade.z;
    float glint = vUvShade.w;
    vec3 sunDir = (veg.sunDir.w > 0.5) ? normalize(veg.sunDir.xyz) : normalize(vec3(0.4, 0.8, 0.3));
    float night = clamp(veg.eye.w, 0.0, 1.0);

    vec3 c;
    if (subPart < 0.5) {
        // Stem and basal leaves harmonized with the painted grass palette.
        vec3 deepGreen = dot(veg.deep[0].rgb, vec3(1.0)) > 0.01 ? veg.deep[0].rgb : vec3(0.06, 0.14, 0.04);
        vec3 midGreen  = dot(veg.middle[0].rgb, vec3(1.0)) > 0.01 ? veg.middle[0].rgb : vec3(0.14, 0.27, 0.07);
        vec3 tipGreen  = dot(veg.bright[0].rgb, vec3(1.0)) > 0.01 ? veg.bright[0].rgb : vec3(0.24, 0.39, 0.11);
        c = tip < 0.5
            ? mix(deepGreen, midGreen, tip * 2.0)
            : mix(midGreen, tipGreen, (tip - 0.5) * 2.0);
        c *= shade * (0.90 + 0.16 * tex.r);
    } else if (subPart > 1.5) {
        // Raised pollen / flower disk center.
        int packed = int(vPetalTip.w + 0.5);
        int centerId = packed & 3;
        c = centerPigment(centerId) * vPetalBase.w;
        c *= 0.86 + 0.22 * smoothstep(0.0, 0.85, n.y);
    } else {
        // Painted petal gradient from inner cup to outer tip with brushstroke texture.
        float grad = smoothstep(0.10, 0.92, vUvShade.y);
        c = mix(vPetalBase.rgb, vPetalTip.rgb, grad) * vPetalBase.w;
        c *= shade * (0.86 + 0.24 * tex.r);
        // Subtle sunlit petal warmth and soft backlit transmission (zero at night).
        float facing = dot(n, sunDir);
        float sunEdge = smoothstep(-0.25, 0.85, facing) * (1.0 - night);
        float transmit = max(0.0, -facing) * grad * 0.14 * (1.0 - night);
        c *= mix(vec3(0.84, 0.89, 0.96), vec3(1.08, 1.04, 0.96), sunEdge) + vec3(transmit);
        c *= 1.0 + glint * 0.14 * (1.0 - night);
    }

    // Soft painted tonal rolloff from vegetation_light.glsl; game deferred lighting
    // handles sun, shadows, dusk and night so flowers never glow in the dark.
    c = paintShoulder(c);

    // Optional debug visualization matching tree/grass conventions.
    int mode = int(veg.debug.x);
    if (mode == 1) c = vec3(1.0, 0.0, 1.0);
    else if (mode == 2) c = vec3(tip);
    else if (mode == 4) c = subPart < 0.5 ? vec3(0.15, 0.70, 0.20) : (subPart > 1.5 ? vec3(0.95, 0.75, 0.10) : vec3(0.90, 0.30, 0.55));

    // Upward-biased normal avoids harsh grazing rim highlights on small petals.
    vec3 form = normalize(mix(n, vec3(0.0, 1.0, 0.0), 0.42));

    uint id = objectData[5].y;
    emission = vec4(0.0, 0.0, 0.0, 1.0);
    // Light category 3 = short grass, matching undergrowth.inc / tree.frag.glsl.
    albedo = vec4(c, (float(3u * 4u) + 67.0) / 255.0);
    normal = vec4(packNormal(form), 1.0);
    objectId = vec4(0.0, 0.0, float(id >> 8u), float(id & 255u)) / 255.0;
    extra = vec4(0.0, 0.0, 0.0, 1.0);
#endif
}
