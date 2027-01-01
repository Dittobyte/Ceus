#version 460

#if !REMASTER_DEPTH
#include "grass_common.glsl"
layout(location = 0) in vec3 colour;
layout(location = 1) in vec3 worldNormal;
layout(location = 2) in vec4 rimData; // xy = blade edge UV, z = backlit rim warmth, w = material flag

layout(location = 0) out vec4 emission;
layout(location = 1) out vec4 albedo;
layout(location = 2) out vec4 normal;
layout(location = 3) out vec4 objectId;
layout(location = 4) out vec4 extra;

vec3 encodeGrassOct(vec3 n) {
    n = normalize(n);
    float denom = abs(n.x) + abs(n.y) + abs(n.z);
    vec2 o = n.xy / max(denom, 1e-6);
    if (n.z <= 0.0) {
        vec2 s = vec2(o.x < 0.0 ? -1.0 : 1.0, o.y < 0.0 ? -1.0 : 1.0);
        o = (1.0 - abs(o.yx)) * s;
    }
    uvec2 bits = uvec2(roundEven((clamp(o, -1.0, 1.0) + 1.0) * 2047.0));
    return vec3(bits.x >> 4, ((bits.x & 15u) << 4) | (bits.y >> 8), bits.y & 255u) / 255.0;
}
#endif

void main() {
#if !REMASTER_DEPTH
    // Always use short-grass lighting category (3) so universal blades match
    // original painted grass and undergrowth consistently regardless of which
    // terrain or grass draw triggered the pass.
    float flags = 12.0 + rimData.w;
    float rimWarmth = rimData.z;
    vec3 outAlbedo = colour;
    float thinEdge = max(abs(rimData.x), smoothstep(0.65, 1.0, rimData.y))
                   * smoothstep(0.20, 0.85, rimData.y);
    outAlbedo *= (1.0 + thinEdge * rimWarmth * vec3(1.18, 0.94, 0.28));
    emission = vec4(0., 0., 0., 1.);
    albedo = vec4(outAlbedo, flags / 255.);
    normal = vec4(encodeGrassOct(worldNormal), 1.);
    objectId = vec4(0., 0., 0., 0.);
    extra = vec4(0., 0., 0., 1.);
#endif
}
