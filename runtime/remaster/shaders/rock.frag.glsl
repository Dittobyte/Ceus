#version 460
#include "original.glsl"
#include "grass_common.glsl"
#include "ground_common.glsl"

layout(location = 1) in vec4 v1;

void main() {
#if REMASTER_GROUND
    vec3 dpdx = dFdx(v1.xyz), dpdy = dFdy(v1.xyz);
#endif
    originalRockFrag();
#if REMASTER_GROUND
    if (grass.time.w == 0.0 || grass.variation.w < 0.5) return;
    vec3 worldPos = v1.xyz;
    float dist = distance(worldPos, grass.eye.xyz);
    // Keep the boulder's sculpted macro normal from originalRockFrag() as baseN,
    // and layer crisp world-space triplanar stone matching the cliff family
    // (blocks on most boulders, combined on ~28% of boulders by stable origin hash).
    vec3 baseN = groundDecodeOct(c2.rgb);
    float rockLayer = v1.w > 0.72 ? 4.0 : 0.0;
    GroundSample s = groundSampleTriplanar(worldPos, dpdx, dpdy, baseN, 4.0, rockLayer, dist);
    c1.rgb = s.albedo * 1.18;
    c2.rgb = groundEncodeOct(s.normal);
    c2.a = s.rough;
#endif
}
