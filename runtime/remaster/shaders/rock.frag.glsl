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
    int area = int(grass.time.z);
    vec3 worldPos = v1.xyz;
    float dist = distance(worldPos, grass.eye.xyz);
    // Keep the boulder's sculpted macro normal from originalRockFrag() as baseN,
    // and layer crisp world-space triplanar stone matching the area's cliff family
    // (blocks on most boulders, combined on ~28% of boulders by stable origin hash).
    vec3 origAlb = c1.rgb;
    vec3 baseN = groundDecodeOct(c2.rgb);
    float origRough = c2.a;
    float rockLayer = v1.w > 0.72 ? 4.0 : 0.0;
    GroundSample s = groundSampleTriplanar(worldPos, dpdx, dpdy, baseN, 4.0, rockLayer, dist);
    // Area-matched rock tone (Fieldlands & Village keep exact 1.18 neutral stone).
    vec3 rockTint = vec3(1.18);
    if (area == 2) {
        rockTint = vec3(1.20, 1.11, 1.01);
    } else if (area == 3) {
        rockTint = vec3(1.15, 1.16, 1.20);
    } else if (area == 4) {
        rockTint = vec3(1.04, 1.06, 1.12);
    } else if (area == 5) {
        rockTint = vec3(0.94, 1.00, 1.11);
    }

    s.albedo *= rockTint;

    // Faceted painterly stone planes, crevice AO, sage lichen dapples, and alpine snow dusting.
    if (groundCliffSculptEnabled(grass.variation.w)) {
        sculptFacetedRock(worldPos, baseN, dist, area, origAlb, v1.w, s);
    }

    vec3 outAlb = s.albedo;
    vec3 outN = s.normal;
    float outRough = s.rough;

    // Glacial ice outcrops in Alabaster Icelands (cool cyan albedo + glossy roughness).
    if (area == 5) {
        float iceMask = smoothstep(0.04, 0.14, origAlb.b - origAlb.r) * smoothstep(0.55, 0.30, origRough);
        if (iceMask > 0.02) {
            GroundSample sIce = groundSampleTriplanar(worldPos, dpdx, dpdy, baseN, 4.5, 7.0, dist);
            float t = smoothstep(0.15, 0.85, iceMask + (sIce.height - s.height) * 0.25);
            outAlb = mix(outAlb, sIce.albedo * vec3(0.95, 1.00, 1.06), t);
            outN = normalize(mix(outN, sIce.normal, t));
            outRough = mix(outRough, sIce.rough, t);
        }
    }

    // Preserve snow caps on alpine boulders / two-layer snow cliffs in Highlands & Icelands.
    if (area == 4 || area == 5) {
        float minC = min(origAlb.r, min(origAlb.g, origAlb.b));
        float maxC = max(origAlb.r, max(origAlb.g, origAlb.b));
        float sat = (maxC - minC) / max(maxC, 1e-4);
        float snowMask = smoothstep(0.32, 0.58, minC) * smoothstep(0.28, 0.10, sat) * smoothstep(0.35, 0.72, baseN.y);
        if (snowMask > 0.02) {
            GroundSample sSnow = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, 5.0, 6.0, dist);
            float t = smoothstep(0.12, 0.78, snowMask + (sSnow.height - s.height) * 0.30);
            outAlb = mix(outAlb, sSnow.albedo * vec3(0.97, 0.99, 1.03), t);
            outN = normalize(mix(outN, sSnow.normal, t));
            outRough = mix(outRough, sSnow.rough, t);
        }
    }

    // Preserve mossy/grassy top layers on two-layer cliff pieces and mossy mounds.
    float greenExcess = origAlb.g - max(origAlb.r, origAlb.b);
    float mossMask = smoothstep(0.015, 0.065, greenExcess) * smoothstep(0.25, 0.65, baseN.y);
    if (mossMask > 0.02) {
        float mn = 0.50 * sin(worldPos.x * 2.1 + worldPos.z * 1.5 + worldPos.y * 1.8)
                 + 0.30 * cos(worldPos.z * 4.3 - worldPos.x * 3.9)
                 + 0.20 * sin(worldPos.x * 8.1 + worldPos.z * 7.3);
        float t = smoothstep(0.10, 0.75, mossMask + (0.5 - s.height) * 0.28 + mn * 0.12);
        vec3 mossAlb = origAlb * (0.90 + 0.22 * (0.5 + 0.5 * mn)) * groundMacroTone(worldPos.xz * 1.2);
        vec3 mossN = normalize(mix(outN, normalize(baseN + vec3(mn * 0.16, 0.20, -mn * 0.16)), 0.5));
        outAlb = mix(outAlb, mossAlb, t);
        outN = normalize(mix(outN, mossN, t));
        outRough = mix(outRough, 0.94, t);
    }

    // Weather-reactive boulder wetness & progressive snow dusting (zero cost when clear).
    float rainWet = clamp(grass.weather.x, 0.0, 1.0);
    float snowDust = clamp(grass.weather.z, 0.0, 1.0);
    float storm = clamp(grass.weather.w, 0.0, 1.0);
    if (rainWet > 0.005 || snowDust > 0.005) {
        if (rainWet > 0.005) {
            float upRock = smoothstep(0.45, 0.82, baseN.y);
            float sideDamp = 0.24 + 0.76 * upRock;
            outAlb *= mix(1.0, 0.74 - 0.06 * storm, rainWet * sideDamp);
            float targetRough = mix(clamp(outRough * 0.74, 0.35, 0.78),
                                    clamp(outRough * 0.36, 0.16, 0.38), upRock);
            outRough = mix(outRough, targetRough, rainWet * (0.45 + 0.55 * upRock));
        }
        if (snowDust > 0.005) {
            float isIce = area == 5 ? smoothstep(0.04, 0.14, origAlb.b - origAlb.r) : 0.0;
            if (isIce < 0.85) {
                float sn = 0.62 * cloud(worldPos.xz * 0.95 + vec2(worldPos.y * 0.45 + 2.1, 3.3))
                         + 0.38 * cloud(worldPos.xz * 2.85 + vec2(worldPos.y * 0.90 + 7.9, 5.1));
                float ledgeUp = smoothstep(0.44, 0.76, outN.y + (sn - 0.48) * 0.28 + (s.height - 0.5) * 0.14);
                float dustAmt = ledgeUp * (1.0 - isIce) * snowDust * (0.74 + 0.20 * storm);
                if (dustAmt > 0.005) {
                    vec3 snowCol = mix(vec3(0.73, 0.79, 0.88), vec3(0.83, 0.88, 0.95), sn);
                    outAlb = mix(outAlb, snowCol, dustAmt);
                    outN = normalize(mix(outN, normalize(baseN + vec3(0.0, 0.30, 0.0)), dustAmt * 0.50));
                    outRough = mix(outRough, 0.84, dustAmt);
                }
            }
        }
    }
    c1.rgb = outAlb;
    c2.rgb = groundEncodeOct(outN);
    c2.a = outRough;
#endif
}
