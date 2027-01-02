#version 460
#include "original.glsl"
#include "grass_common.glsl"
#include "ground_common.glsl"

#if defined(REMASTER_GROUND)
// Read both splat weight slices with centre-corrected UV.
bool splatWeights(out vec4 first, out vec4 second, out float total) {
    if (textureSize(t1, 0).z < 2) {
        first = vec4(0.);
        second = vec4(0.);
        total = 0.;
        return false;
    }
    vec4 scale = rscale[2];
    vec2 size = max(vec2(1), floor(vec2(textureSize(t1, 0).xy) * scale.zw / scale.xy + .5));
    vec2 uv = uvs((v0.xy * (size - 1.) + .5) / size, scale);
    first = texture(t1, vec3(uv, 0.));
    second = texture(t1, vec3(uv, 1.));
    total = dot(first + second, vec4(1.));
    return total > 0.;
}

// The same material slot can be a path in another area. Accept only known pairs.
float grassCoverage(int area, vec4 first, vec4 second, float total) {
    if (total <= 0.) return 0.;
#if REMASTER_VARIANT == 165
    if (area < 1 || area > 4) return 0.;
    if (area == 2) return (first.a + second.r) / total;
    if (area == 3) return first.b / total;
    if (area == 4) return second.r / total;
    return (first.b + first.a) / total;
#elif REMASTER_VARIANT == 161
    if (area != 6) return 0.;
    return (first.g + first.b) / total;
#elif REMASTER_VARIANT == 157
    if (area != 6) return 0.;
    return (first.b + first.a) / total;
#else
    return 0.;
#endif
}
#else
// The same material slot can be a path in another area. Accept only known pairs.
float grassCoverage(int area) {
#if REMASTER_VARIANT == 165
    if (area < 1 || area > 4) return 0.;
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
    if (area == 4) return second.r / total;
#elif REMASTER_VARIANT == 161
    return (first.g + first.b) / total;
#endif
    return (first.b + first.a) / total;
}
#endif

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

#if REMASTER_GROUND

layout(set = 1, binding = 31) uniform sampler2D groundLeafCarpet;

vec3 terrainBaseNormal() {
    vec4 scale = rscale[1];
    vec2 size = max(vec2(1), floor(vec2(textureSize(t0, 0).xy) * scale.zw / scale.xy + .5));
    vec2 uv = uvs((v0.xy * (size - 1.) + .5) / size, scale);
    return normalize(texture(t0, uv).rgb * 2. - 1.);
}

void applyGroundTextures(int area, vec4 first, vec4 second, float total, vec3 dpdx, vec3 dpdy) {
#if REMASTER_VARIANT != 165 && REMASTER_VARIANT != 161 && REMASTER_VARIANT != 157
    return;
#else
    if (total <= 0.) return;
    float invTotal = 1.0 / total;
    float wCliff = 0.0, wSoil = 0.0, wGravel = 0.0, wSand = 0.0;
    float wMud = 0.0, wSnow = 0.0, wIce = 0.0, wLeaves = 0.0, wMossRock = 0.0;

    // (one tile size per layer and area, never one blended by the splat weights: the coordinate is the world position,
    // hundreds of metres, over the tile, so a tile that changes from pixel to pixel squeezes dozens of repeats into the
    // blend - contour rings of squashed pebbles, at a mip level that knows nothing of it)
    float cliffTile = 5.0, soilTile = 2.5, gravelTile = 2.5, sandTile = 3.0;
    float mudTile = 2.5, snowTile = 6.0, iceTile = 6.0, leavesTile = 1.6;
    vec3 cliffTint = vec3(1.0), soilTint = vec3(1.0), gravelTint = vec3(1.0);
    vec3 sandTint = vec3(1.0), mudTint = vec3(1.0), snowTint = vec3(1.0);
    vec3 iceTint = vec3(0.92, 0.97, 1.04), leavesTint = vec3(1.0);
    float gravelRoughScale = 1.0, sandRoughScale = 1.0, mudRoughScale = 1.0;
    float cliffFrost = 0.0;
    float wLava = 0.0;

#if REMASTER_VARIANT == 165
    if (area < 1 || area > 5) return;
    if (area == 1) {
        // Obsidian Fieldlands: keep existing cliffs (0,1), gravel (6), soil (7) unchanged;
        // add green/mossy soil (4) and leaf litter (5).
        wCliff = (first.r + first.g) * invTotal;
        float wSoil01 = second.a * invTotal;
        float wSoil02 = second.r * invTotal;
        wSoil = wSoil01 + wSoil02;
        if (wSoil > 0.001) {
            float tMoss = wSoil02 / wSoil;
            soilTint = mix(vec3(1.0), vec3(0.80, 0.88, 0.70), tMoss);
        }
        wLeaves = second.g * invTotal;
        leavesTint = vec3(1.00, 0.96, 0.90);
        wGravel = second.b * invTotal;
        wMossRock = (first.b + first.a + second.r) * invTotal;
    } else if (area == 2) {
        // Crimson Mirelands: cliffs (0,1), damp mire gravels (2,5), wet mud (6), leaf litter (7).
        float wC4 = first.r * invTotal;
        float wC3 = first.g * invTotal;
        wCliff = wC4 + wC3;
        cliffTile = 4.5;
        if (wCliff > 0.001) {
            cliffTint = mix(vec3(1.04, 0.96, 0.88), vec3(0.95, 0.87, 0.79), wC3 / wCliff);
        }
        float wG1 = first.b * invTotal;
        float wG2 = second.g * invTotal;
        wGravel = wG1 + wG2;
        if (wGravel > 0.001) {
            float tG2 = wG2 / wGravel;
            gravelTile = 2.75;
            gravelTint = mix(vec3(0.64, 0.58, 0.50), vec3(0.70, 0.62, 0.52), tG2);
            gravelRoughScale = mix(0.84, 0.95, tG2);
        }
        wMud = second.b * invTotal;
        mudRoughScale = 0.84;
        wLeaves = second.a * invTotal;
        leavesTile = 1.5;
        leavesTint = vec3(0.96, 0.84, 0.70);
    } else if (area == 3) {
        // Cobalt Coastlands: coastal cliff (0), rocky beach02 (1), coastal gravels (3,4),
        // volcanic basalt lava01 (5), bright sand01 (6, UNCHANGED), damp beach01 (7).
        float wC4 = first.r * invTotal;
        float wB2 = first.g * invTotal;
        wCliff = wC4 + wB2;
        if (wCliff > 0.001) {
            float tB2 = wB2 / wCliff;
            cliffTile = 4.75;
            cliffTint = mix(vec3(0.98, 0.99, 1.03), vec3(0.88, 0.90, 0.92), tB2);
        }
        float wG1 = first.a * invTotal;
        float wG2 = second.r * invTotal;
        wGravel = wG1 + wG2;
        if (wGravel > 0.001) {
            float tG2 = wG2 / wGravel;
            gravelTile = 2.4;
            gravelTint = mix(vec3(0.95, 0.96, 0.98), vec3(0.76, 0.78, 0.80), tG2);
            gravelRoughScale = mix(1.0, 0.78, tG2);
        }
        wLava = second.g * invTotal;
        float wS1 = second.b * invTotal;
        float wB1 = second.a * invTotal;
        wSand = wS1 + wB1;
        if (wSand > 0.001) {
            float tB1 = wB1 / wSand;
            // Pure sand01 (slot 6) keeps exact vec3(1.0) brightness and 1.0 roughness scale.
            sandTint = mix(vec3(1.0), vec3(0.84, 0.83, 0.80), tB1);
            sandRoughScale = mix(1.0, 0.86, tB1);
        }
    } else if (area == 4) {
        // Coronet Highlands: cliffs (0,1), soils (2,5), gravels (3,6), snow (7).
        // Slot 4 (glass02 highland grass) stays unreplaced and height-blends cleanly.
        float wC1 = first.r * invTotal;
        float wC2 = first.g * invTotal;
        wCliff = wC1 + wC2;
        if (wCliff > 0.001) {
            float tC2 = wC2 / wCliff;
            cliffTile = 4.5;
            cliffTint = mix(vec3(0.90, 0.91, 0.96), vec3(0.78, 0.80, 0.86), tC2);
        }
        wSoil = first.b * invTotal;
        soilTint = vec3(0.86, 0.82, 0.76);
        wMud = second.g * invTotal;
        mudTint = vec3(0.84, 0.82, 0.80);
        float wG1 = first.a * invTotal;
        float wG2 = second.b * invTotal;
        wGravel = wG1 + wG2;
        if (wGravel > 0.001) {
            float tG2 = wG2 / wGravel;
            gravelTint = mix(vec3(0.84, 0.85, 0.88), vec3(0.74, 0.75, 0.79), tG2);
            gravelRoughScale = 0.88;
        }
        wSnow = second.a * invTotal;
        snowTile = 6.5;
        snowTint = vec3(0.97, 0.98, 1.02);
    } else if (area == 5) {
        // Alabaster Icelands: mountain rocks (0,1), frozen grounds (2,7), snows (3,5,6), ice (4).
        float wM2 = first.r * invTotal;
        float wM1 = first.g * invTotal;
        wCliff = wM2 + wM1;
        if (wCliff > 0.001) {
            float tM1 = wM1 / wCliff;
            cliffTile = 5.0;
            cliffTint = mix(vec3(0.80, 0.85, 0.94), vec3(0.70, 0.76, 0.86), tM1);
        }
        cliffFrost = 1.0;
        wSoil = first.b * invTotal;
        soilTile = 2.2;
        soilTint = vec3(0.72, 0.76, 0.82);
        wGravel = second.a * invTotal;
        gravelTile = 2.2;
        gravelTint = vec3(0.78, 0.82, 0.88);
        float wSn1 = second.g * invTotal;
        float wSn2 = (first.a + second.b) * invTotal;
        wSnow = wSn1 + wSn2;
        if (wSnow > 0.001) {
            float tSn2 = wSn2 / wSnow;
            snowTile = 6.0;
            snowTint = mix(vec3(0.98, 0.99, 1.03), vec3(0.95, 0.97, 1.02), tSn2);
        }
        wIce = second.r * invTotal;
    }
#elif REMASTER_VARIANT == 161
    // Jubilife Village (runtime area ID 6, ha_area00):
    // cliff01 (0), grass (1,2 handled by remaster_grass), sand01 (3), sand03 (4),
    // gravel02 (5), gravel01 (6).
    if (area != 6) return;
    wCliff = first.r * invTotal;
    cliffTile = 4.0;
    cliffTint = vec3(1.02, 1.00, 0.96);
    float wS1 = first.a * invTotal;
    float wS3 = second.r * invTotal;
    wSand = wS1 + wS3;
    if (wSand > 0.001) {
        float tS3 = wS3 / wSand;
        sandTint = mix(vec3(1.0), vec3(0.92, 0.90, 0.85), tS3);
        sandRoughScale = mix(1.0, 0.88, tS3);
    }
    float wG2 = second.g * invTotal;
    float wG1 = second.b * invTotal;
    wGravel = wG1 + wG2;
    if (wGravel > 0.001) {
        float tG2 = wG2 / wGravel;
        gravelTile = 2.25;
        gravelTint = mix(vec3(0.98, 0.95, 0.90), vec3(0.93, 0.91, 0.88), tG2);
    }
#elif REMASTER_VARIANT == 157
    // Jubilife Village sub-area (runtime area ID 6, ha_area00_s02, Fieldlands slot order):
    if (area != 6) return;
    wCliff = (first.r + first.g) * invTotal;
    float wSoil01 = second.a * invTotal;
    float wSoil02 = second.r * invTotal;
    wSoil = wSoil01 + wSoil02;
    if (wSoil > 0.001) {
        soilTint = mix(vec3(1.0), vec3(0.80, 0.88, 0.70), wSoil02 / wSoil);
    }
    wLeaves = second.g * invTotal;
    wGravel = second.b * invTotal;
#endif

    vec3 baseN = terrainBaseNormal();
    // On Fieldlands steep grassy walls (baseN.y < 0.62), promote stretched grass
    // into crisp mossy rock so mountains are never half-new and half-stretched-old.
    float steepMoss = 0.0;
    if (area == 1 && wMossRock > 0.05 && baseN.y < 0.62) {
        steepMoss = smoothstep(0.62, 0.42, baseN.y) * wMossRock;
        wCliff += steepMoss;
    }

    float wRep = min(1.0, wCliff + wSoil + wGravel + wSand + wMud + wSnow + wIce + wLeaves + wLava);
    float wOrig = max(0.0, 1.0 - wRep);

    vec3 worldPos = v1.xyz;
    float dist = distance(worldPos, grass.eye.xyz);

    GroundSample sLeavesRaw;
    bool hasLeavesRaw = false;
    float surfHeight = 0.48;

    if (wRep > 0.001) {
        // Sample only active replaced layers; accumulate both linear and height-modulated weights.
        GroundSample sCliff, sSoil, sGravel, sSand, sMud, sSnow, sIce, sLeaves, sLava;
        float hwCliff = 0.0, hwSoil = 0.0, hwGravel = 0.0, hwSand = 0.0;
        float hwMud = 0.0, hwSnow = 0.0, hwIce = 0.0, hwLeaves = 0.0, hwLava = 0.0;

        if (wCliff > 0.004) {
            // World-space 25-60 m irregular zones: ~60% blocks (layer 0) on lower/rounder rock,
            // ~40% combined (layer 4) on steep high walls. Outside the change zone only one set is read.
            float zf = 0.50 * sin(worldPos.x * 0.085 + worldPos.z * 0.055 + 0.7 * sin(worldPos.z * 0.042 - worldPos.x * 0.031))
                     + 0.35 * cos(worldPos.z * 0.072 - worldPos.x * 0.061 + 0.6 * cos(worldPos.x * 0.038 + worldPos.z * 0.048))
                     + 0.15 * sin(worldPos.y * 0.11 + worldPos.x * 0.04);
            float steep = smoothstep(0.45, 0.15, abs(baseN.y));
            float zone = zf * 0.5 + 0.5 + 0.16 * (steep - 0.5);
            if (zone <= 0.48) {
                sCliff = groundSampleTriplanar(worldPos, dpdx, dpdy, baseN, cliffTile, 0.0, dist);
            } else if (zone >= 0.62) {
                sCliff = groundSampleTriplanar(worldPos, dpdx, dpdy, baseN, cliffTile, 4.0, dist);
            } else {
                GroundSample sBlk = groundSampleTriplanar(worldPos, dpdx, dpdy, baseN, cliffTile, 0.0, dist);
                GroundSample sCmb = groundSampleTriplanar(worldPos, dpdx, dpdy, baseN, cliffTile, 4.0, dist);
                float t = smoothstep(0.48, 0.62, zone + (sCmb.height - sBlk.height) * 0.18);
                sCliff.albedo = mix(sBlk.albedo, sCmb.albedo, t);
                sCliff.normal = normalize(mix(sBlk.normal, sCmb.normal, t));
                sCliff.rough = mix(sBlk.rough, sCmb.rough, t);
                sCliff.height = mix(sBlk.height, sCmb.height, t);
            }
            sCliff.albedo *= cliffTint;
            // Natural yellow-green moss starting in cracks and on rough upper ledges
            // (broken up by world-space noise with cushion relief, suppressed at the cliff foot
            // so grass fades softly into stone without flat mint patches).
            if (area == 1 && (steepMoss > 0.01 || first.g > 0.02 || wMossRock > 0.15)) {
                float mn = 0.50 * sin(worldPos.x * 1.9 + worldPos.z * 1.3 + 1.1 * sin(worldPos.y * 2.3))
                         + 0.30 * cos(worldPos.z * 4.1 - worldPos.x * 3.7 + worldPos.y * 2.9)
                         + 0.20 * sin(worldPos.x * 8.3 + worldPos.z * 7.1);
                float cushion = 0.5 + 0.5 * mn;
                float inCrack = smoothstep(0.46, 0.18, sCliff.height);
                float onLedge = smoothstep(0.42, 0.72, sCliff.normal.y);
                float footFade = smoothstep(0.30, 0.06, wOrig);
                float rawMoss = max(inCrack * 0.65, onLedge) + (cushion - 0.5) * 0.55;
                float mossAmt = smoothstep(0.54, 0.78, rawMoss) * footFade * 0.78;
                // Darker, warmer yellow-green matched to nearby Fieldlands grass
                vec3 mossCol = vec3(0.052, 0.088, 0.016) * (0.82 + 0.36 * cushion) * groundMacroTone(worldPos.xz * 1.3);
                sCliff.albedo = mix(sCliff.albedo, mossCol, mossAmt);
                sCliff.normal = normalize(mix(sCliff.normal, normalize(sCliff.normal + vec3(mn * 0.18, 0.22, -mn * 0.18)), mossAmt * 0.55));
                sCliff.rough = mix(sCliff.rough, 0.95, mossAmt);
            }
            // Subtle windblown frost & snow dusting on upward-facing Icelands mountain ledges.
            if (cliffFrost > 0.5) {
                float fn = 0.6 * sin(worldPos.x * 0.65 + worldPos.z * 0.52) + 0.4 * cos(worldPos.z * 1.3 - worldPos.x * 1.1);
                float onLedge = smoothstep(0.52, 0.80, sCliff.normal.y + fn * 0.10 + (sCliff.height - 0.5) * 0.16);
                float frostAmt = onLedge * 0.68;
                sCliff.albedo = mix(sCliff.albedo, vec3(0.76, 0.82, 0.90) * groundMacroTone(worldPos.xz), frostAmt);
                sCliff.rough = mix(sCliff.rough, 0.86, frostAmt);
            }
            if (groundCliffSculptEnabled(grass.variation.w))
                sculptCliffFace(worldPos, baseN, dist, int(grass.time.z + 0.5), wOrig, sCliff);
            hwCliff = wCliff * (0.28 + 0.72 * sCliff.height);
        }
        if (wSoil > 0.004) {
            sSoil = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, soilTile, 1.0, dist);
            sSoil.albedo *= soilTint;
            hwSoil = wSoil * (0.28 + 0.72 * sSoil.height);
        }
        if (wGravel > 0.004) {
            sGravel = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, gravelTile, 2.0, dist);
            sGravel.albedo *= gravelTint;
            sGravel.rough = clamp(sGravel.rough * gravelRoughScale, 0.15, 0.98);
            hwGravel = wGravel * (0.28 + 0.72 * sGravel.height);
        }
        if (wSand > 0.004) {
            sSand = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, sandTile, 3.0, dist);
            sSand.albedo *= sandTint;
            sSand.rough = clamp(sSand.rough * sandRoughScale, 0.15, 0.98);
            hwSand = wSand * (0.28 + 0.72 * sSand.height);
        }
        if (wMud > 0.004) {
            sMud = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, mudTile, 5.0, dist);
            sMud.albedo *= mudTint;
            sMud.rough = clamp(sMud.rough * mudRoughScale, 0.15, 0.98);
            hwMud = wMud * (0.28 + 0.72 * sMud.height);
        }
        if (wSnow > 0.004) {
            sSnow = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, snowTile, 6.0, dist);
            sSnow.albedo *= snowTint;
            hwSnow = wSnow * (0.28 + 0.72 * sSnow.height);
        }
        if (wIce > 0.004) {
            sIce = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, iceTile, 7.0, dist);
            sIce.albedo *= iceTint;
            hwIce = wIce * (0.28 + 0.72 * sIce.height);
        }
        if (wLeaves > 0.004) {
            sLeavesRaw = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, leavesTile, 8.0, dist);
            hasLeavesRaw = true;
            sLeaves = sLeavesRaw;
            sLeaves.albedo *= leavesTint;
            hwLeaves = wLeaves * (0.28 + 0.72 * sLeaves.height);
        }
        if (wLava > 0.004) {
            sLava = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, 4.5, 4.0, dist);
            sLava.albedo *= vec3(0.32, 0.31, 0.33);
            sLava.rough = mix(sLava.rough, 0.95, 0.5);
            hwLava = wLava * (0.28 + 0.72 * sLava.height);
        }

        float hwOrig = wOrig * (0.28 + 0.72 * 0.48);
        float hwSum = hwCliff + hwSoil + hwGravel + hwSand + hwMud + hwSnow + hwIce + hwLeaves + hwLava + hwOrig;
        if (hwSum > 1e-5) {
            float invHw = 1.0 / hwSum;

            // Height-modulated border blend so raised stones/pebbles/leaves/snowdrifts peek through neighbors.
            const float hMix = 0.55;
            float bCliff  = wCliff  > 0.004 ? mix(wCliff,  hwCliff  * invHw, hMix) : 0.0;
            float bSoil   = wSoil   > 0.004 ? mix(wSoil,   hwSoil   * invHw, hMix) : 0.0;
            float bGravel = wGravel > 0.004 ? mix(wGravel, hwGravel * invHw, hMix) : 0.0;
            float bSand   = wSand   > 0.004 ? mix(wSand,   hwSand   * invHw, hMix) : 0.0;
            float bMud    = wMud    > 0.004 ? mix(wMud,    hwMud    * invHw, hMix) : 0.0;
            float bSnow   = wSnow   > 0.004 ? mix(wSnow,   hwSnow   * invHw, hMix) : 0.0;
            float bIce    = wIce    > 0.004 ? mix(wIce,    hwIce    * invHw, hMix) : 0.0;
            float bLeaves = wLeaves > 0.004 ? mix(wLeaves, hwLeaves * invHw, hMix) : 0.0;
            float bLava   = wLava   > 0.004 ? mix(wLava,   hwLava   * invHw, hMix) : 0.0;
            float bOrig   = wOrig   > 0.001 ? mix(wOrig,   hwOrig   * invHw, hMix) : 0.0;

            // Tighten the cliff-to-grass foot into an uneven height-following edge,
            // keeping a gentle soft transition at the grass boundary (no abrupt paint edge).
            if (wCliff > 0.004 && wOrig > 0.004 && (wSoil + wGravel + wSand + wMud + wSnow + wIce + wLeaves + wLava) < 0.05) {
                float edge = wCliff + (sCliff.height - 0.48) * 0.34;
                float crisp = smoothstep(0.24, 0.54, edge) * smoothstep(0.0, 0.08, wCliff);
                float pair = bCliff + bOrig;
                bCliff = pair * crisp;
                bOrig = pair * (1.0 - crisp);
            }

            float bSum = bCliff + bSoil + bGravel + bSand + bMud + bSnow + bIce + bLeaves + bLava + bOrig;
            float invB = 1.0 / max(bSum, 1e-5);
            bCliff *= invB; bSoil *= invB; bGravel *= invB; bSand *= invB; bMud *= invB;
            bSnow *= invB; bIce *= invB; bLeaves *= invB; bLava *= invB; bOrig *= invB;

            vec3 outAlb = vec3(0.0);
            vec3 outN = vec3(0.0);
            float outRough = 0.0;
            float outHeight = 0.0;
            if (bOrig > 0.001) {
                outAlb += c1.rgb * bOrig;
                outN += groundDecodeOct(c2.rgb) * bOrig;
                outRough += c2.a * bOrig;
                outHeight += 0.48 * bOrig;
            }
            if (bCliff  > 0.0) { outAlb += sCliff.albedo  * bCliff;  outN += sCliff.normal  * bCliff;  outRough += sCliff.rough  * bCliff;  outHeight += sCliff.height  * bCliff; }
            if (bSoil   > 0.0) { outAlb += sSoil.albedo   * bSoil;   outN += sSoil.normal   * bSoil;   outRough += sSoil.rough   * bSoil;   outHeight += sSoil.height   * bSoil; }
            if (bGravel > 0.0) { outAlb += sGravel.albedo * bGravel; outN += sGravel.normal * bGravel; outRough += sGravel.rough * bGravel; outHeight += sGravel.height * bGravel; }
            if (bSand   > 0.0) { outAlb += sSand.albedo   * bSand;   outN += sSand.normal   * bSand;   outRough += sSand.rough   * bSand;   outHeight += sSand.height   * bSand; }
            if (bMud    > 0.0) { outAlb += sMud.albedo    * bMud;    outN += sMud.normal    * bMud;    outRough += sMud.rough    * bMud;    outHeight += sMud.height    * bMud; }
            if (bSnow   > 0.0) { outAlb += sSnow.albedo   * bSnow;   outN += sSnow.normal   * bSnow;   outRough += sSnow.rough   * bSnow;   outHeight += sSnow.height   * bSnow; }
            if (bIce    > 0.0) { outAlb += sIce.albedo    * bIce;    outN += sIce.normal    * bIce;    outRough += sIce.rough    * bIce;    outHeight += sIce.height    * bIce; }
            if (bLeaves > 0.0) { outAlb += sLeaves.albedo * bLeaves; outN += sLeaves.normal * bLeaves; outRough += sLeaves.rough * bLeaves; outHeight += sLeaves.height * bLeaves; }
            if (bLava   > 0.0) { outAlb += sLava.albedo   * bLava;   outN += sLava.normal   * bLava;   outRough += sLava.rough   * bLava;   outHeight += sLava.height   * bLava; }

            c1.rgb = outAlb;
            c2.rgb = groundEncodeOct(outN);
            c2.a = outRough;
            surfHeight = outHeight;
        }
    }

    // Canopy fallen-leaves carpet under standing trees (512x512 R8_UNORM map).
    // Bound to a 1x1 zero texture when CEUS_LEAF_CARPET=0 or unavailable -> exact 0 contribution.
    if (worldPos.x >= 0.0 && worldPos.x <= 1025.0 && worldPos.z >= 0.0 && worldPos.z <= 1025.0) {
        vec2 carpetUV = clamp(worldPos.xz / 1025.0, vec2(0.0), vec2(1.0));
        float carpetRaw = texture(groundLeafCarpet, carpetUV).r;
        if (carpetRaw > 0.01) {
            float surfaceAllow = clamp(wOrig + wSoil + wLeaves + 0.45 * wMud, 0.0, 1.0)
                               * smoothstep(0.56, 0.82, baseN.y);
            if (surfaceAllow > 0.01) {
                float carpetTile = area == 2 ? 1.50 : (area == 4 ? 1.55 : ((area == 3 || area == 5) ? 1.40 : 1.60));
                if (!hasLeavesRaw) {
                    sLeavesRaw = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, carpetTile, 8.0, dist);
                    hasLeavesRaw = true;
                }
                const mat2 rotL = mat2(0.80, -0.60, 0.60, 0.80);
                vec2 lp = worldPos.xz;
                float nCoarse = cloud(lp * 0.24 + vec2(3.7, 8.1));
                float nMid    = cloud((rotL * lp) * 0.68 + vec2(nCoarse * 1.4, -nCoarse * 1.1) + vec2(11.3, 4.9));
                float nFine   = cloud(lp * 1.85 + vec2(-nMid * 1.1, nCoarse * 0.9) + vec2(2.3, 15.7));
                float fbm     = 0.48 * nCoarse + 0.34 * nMid + 0.18 * nFine;

                // Break up Gaussian canopy discs with organic FBM + individual leaf height relief.
                float organic = carpetRaw + (fbm - 0.50) * 0.44 + (sLeavesRaw.height - 0.48) * 0.42;
                float carpetMask = smoothstep(0.14, 0.56, organic)
                                 * smoothstep(0.015, 0.12, carpetRaw)
                                 * surfaceAllow;

                if (carpetMask > 0.005) {
                    float hueMix = clamp(0.50 * nCoarse + 0.34 * nFine + (sLeavesRaw.height - 0.48) * 0.32, 0.0, 1.0);
                    vec3 carpetTint = vec3(1.0);
                    float maxStrength = 0.94;
                    if (area == 2) {
                        // Crimson Mirelands: rich autumn gold, burnt amber & crimson leaves.
                        vec3 crimson = vec3(1.52, 0.46, 0.26);
                        vec3 amber   = vec3(1.60, 0.88, 0.28);
                        vec3 gold    = vec3(1.66, 1.34, 0.44);
                        carpetTint = hueMix < 0.5
                            ? mix(crimson, amber, hueMix * 2.0)
                            : mix(amber, gold, (hueMix - 0.5) * 2.0);
                        maxStrength = 0.97;
                    } else if (area == 4) {
                        // Coronet Highlands: autumn rust & golden birch leaves.
                        carpetTint = mix(vec3(1.36, 0.72, 0.36), vec3(1.48, 1.22, 0.48), hueMix);
                        maxStrength = 0.90;
                    } else if (area == 3) {
                        // Cobalt Coastlands: warm dry pine needles & sunlit coastal duff.
                        carpetTint = mix(vec3(1.04, 0.88, 0.58), vec3(0.98, 0.94, 0.66), hueMix);
                        maxStrength = 0.62;
                    } else if (area == 5) {
                        // Alabaster Icelands: conifer needles & frost-rimmed litter.
                        carpetTint = mix(vec3(0.76, 0.77, 0.81), vec3(0.84, 0.82, 0.79), hueMix);
                        maxStrength = 0.52;
                    } else {
                        // Obsidian Fieldlands (1) & Jubilife Village (6): sunlit golden-ochre, warm chestnut & russet leaves.
                        vec3 ochre    = vec3(1.32, 1.06, 0.52);
                        vec3 chestnut = vec3(1.42, 0.78, 0.36);
                        vec3 russet   = vec3(1.36, 0.58, 0.30);
                        carpetTint = hueMix < 0.55
                            ? mix(ochre, chestnut, hueMix / 0.55)
                            : mix(chestnut, russet, (hueMix - 0.55) / 0.45);
                        maxStrength = 0.94;
                    }

                    vec3 carpetAlb = sLeavesRaw.albedo * carpetTint;
                    if (area == 5) {
                        // Subtle pale frost rim on the highest leaf edges in Alabaster Icelands.
                        float frostRim = smoothstep(0.60, 0.86, sLeavesRaw.height + (nFine - 0.5) * 0.18);
                        carpetAlb = mix(carpetAlb, vec3(0.72, 0.79, 0.88) * groundMacroTone(worldPos.xz), frostRim * 0.45);
                    }

                    float hBlend = clamp(carpetMask * maxStrength, 0.0, 0.97);
                    float hwLeaf = hBlend * (0.20 + 0.80 * sLeavesRaw.height);
                    float hwBase = (1.0 - hBlend) * (0.20 + 0.80 * 0.42);
                    float finalW = mix(hBlend, hwLeaf / max(hwLeaf + hwBase, 1e-5), 0.72);

                    c1.rgb = mix(c1.rgb, carpetAlb, finalW);
                    c2.rgb = groundEncodeOct(normalize(mix(groundDecodeOct(c2.rgb), sLeavesRaw.normal, finalW)));
                    c2.a = mix(c2.a, clamp(mix(sLeavesRaw.rough, 0.90, 0.25), 0.15, 0.98), finalW);
                }
            }
        }
    }

    // Weather-reactive surfaces (PR #7): wet dirt roads, sky-reflecting rut puddles
    // with raindrop ripples, damp cliffs/turf, and progressive snow dusting.
    // Branched out at zero GPU cost when clear (rain_wetness == 0 && snow_dust == 0).
    float rainWet = clamp(grass.weather.x, 0.0, 1.0);
    float puddleFill = clamp(grass.weather.y, 0.0, 1.0);
    float snowDust = clamp(grass.weather.z, 0.0, 1.0);
    float storm = clamp(grass.weather.w, 0.0, 1.0);
    if (rainWet > 0.005 || snowDust > 0.005) {
        vec3 curAlb = c1.rgb;
        vec3 curN = groundDecodeOct(c2.rgb);
        float curRough = c2.a;
        float wRoad = clamp(wSoil + wGravel + wMud + wSand, 0.0, 1.0);
        float wDryMat = clamp(wSnow + wIce + wLava, 0.0, 1.0);
        float nonFrozen = 1.0 - wDryMat;

        if (rainWet > 0.005 && nonFrozen > 0.005) {
            // 1. Porous wet soil/gravel/mud/sand darkening and damp sheen.
            float roadWet = rainWet * wRoad * nonFrozen;
            if (roadWet > 0.005) {
                vec3 wetSoilTint = vec3(0.56, 0.52, 0.48) - vec3(0.06, 0.05, 0.04) * storm;
                curAlb *= mix(vec3(1.0), wetSoilTint, roadWet);
                curRough = mix(curRough, clamp(curRough * 0.46, 0.22, 0.50), roadWet);
            }

            // 2. Organic height-based rain puddles in gentle dirt/path/gravel/mud/sand ruts.
            float flatRoad = smoothstep(0.90, 0.96, baseN.y) * wRoad * nonFrozen * (1.0 - clamp(wCliff, 0.0, 1.0));
            float puddleDist = 1.0 - smoothstep(55.0, 125.0, dist);
            if (flatRoad > 0.01 && puddleFill > 0.005 && puddleDist > 0.005) {
                const mat2 pRot = mat2(0.80, -0.60, 0.60, 0.80);
                vec2 wp = worldPos.xz;
                vec2 pWarp = vec2(cloud(wp * 0.19 + vec2(4.1, 7.3)),
                                  cloud((pRot * wp) * 0.23 + vec2(9.2, 2.7))) - 0.5;
                vec2 bp = wp + pWarp * 1.85;
                float basinLo = cloud(bp * 0.34 + vec2(1.7, 5.9));
                float basinMid = cloud((pRot * bp) * 0.88 + vec2(6.3, 3.1));
                float basin = 0.66 * basinLo + 0.34 * basinMid;
                float cavity = (1.0 - surfHeight) * 0.42 + (1.0 - basin) * 0.72;
                float fillThresh = mix(0.84, 0.54, puddleFill);

                // Dark waterlogged mud halo immediately bordering each puddle basin.
                float rimHalo = smoothstep(fillThresh - 0.12, fillThresh + 0.02, cavity)
                              * (1.0 - smoothstep(fillThresh + 0.01, fillThresh + 0.10, cavity))
                              * flatRoad * puddleDist;
                curAlb *= mix(1.0, 0.74, rimHalo * rainWet);
                curRough = mix(curRough, 0.18, rimHalo * rainWet * 0.65);

                float puddleMask = smoothstep(fillThresh, fillThresh + 0.10, cavity) * flatRoad * puddleDist;
                if (puddleMask > 0.005) {
                    vec3 puddleN = vec3(0.0, 1.0, 0.0);
                    // Concentric animated raindrop ripples (frozen at t = 0 under CEUS_REMASTER_STILL=1).
                    float rippleNear = 1.0 - smoothstep(14.0, 38.0, dist);
                    if (rippleNear > 0.005) {
                        float t = grass.time.x;
                        vec2 ripN = vec2(0.0);
                        float rate = 1.05 + 0.45 * storm;
                        for (int rl = 0; rl < 2; ++rl) {
                            float sc = rl == 0 ? 1.35 : 2.25;
                            vec2 gp = wp * sc + vec2(float(rl) * 17.3, float(rl) * 9.1);
                            vec2 cid = floor(gp);
                            float h0 = hash(cid + vec2(3.1, 7.7));
                            float h1 = hash(cid + vec2(11.3, 5.9));
                            float h2 = hash(cid + vec2(19.7, 2.3));
                            vec2 center = cid + vec2(0.22 + 0.56 * h0, 0.22 + 0.56 * h1);
                            vec2 dvec = gp - center;
                            float r = length(dvec);
                            float phase = fract(t * rate + h2);
                            float ringR = phase * 0.44;
                            float fade = (1.0 - phase) * (1.0 - phase) * smoothstep(0.0, 0.06, phase);
                            float env = exp(-pow((r - ringR) * 14.0, 2.0)) * fade;
                            float wave = sin((r - ringR) * 44.0) * env;
                            vec2 rdir = dvec / max(r, 1e-4);
                            ripN += rdir * wave * (rl == 0 ? 0.085 : 0.055);
                        }
                        float ripGain = rippleNear * (0.55 + 0.45 * storm);
                        puddleN = normalize(vec3(ripN.x * ripGain, 1.0, ripN.y * ripGain));
                    }

                    // Fresnel-weighted cool overcast sky-reflection tint + mirror roughness 0.04.
                    vec3 toEye = grass.eye.xyz - worldPos;
                    float eyeLen = max(length(toEye), 1e-4);
                    vec3 viewV = toEye / eyeLen;
                    float ndotv = clamp(dot(puddleN, viewV), 0.0, 1.0);
                    float fresnel = 0.10 + 0.80 * pow(1.0 - ndotv, 3.0);
                    vec3 skyRefl = mix(vec3(0.42, 0.49, 0.58), vec3(0.29, 0.36, 0.48), storm);
                    vec3 puddleBed = curAlb * 0.62;
                    vec3 puddleCol = mix(puddleBed, skyRefl, clamp(fresnel * (0.64 + 0.26 * puddleFill), 0.0, 0.86));

                    curAlb = mix(curAlb, puddleCol, puddleMask);
                    curN = normalize(mix(curN, puddleN, puddleMask));
                    curRough = mix(curRough, 0.04, puddleMask);
                }
            }

            // 3. Wet cliff rock darkening & damp upward sheen.
            if (wCliff > 0.005) {
                float upCliff = smoothstep(0.45, 0.80, baseN.y);
                float rockWet = rainWet * wCliff * (0.28 + 0.72 * upCliff);
                curAlb *= mix(1.0, 0.76 - 0.06 * storm, rockWet);
                curRough = mix(curRough, clamp(curRough * 0.45, 0.22, 0.52), rainWet * wCliff * upCliff);
            }

            // 4. Damp grass ground & leaf-litter deepening.
            float turfW = clamp(wOrig + wLeaves, 0.0, 1.0) * nonFrozen;
            if (turfW > 0.005) {
                curAlb *= mix(vec3(1.0), vec3(0.76, 0.80, 0.85), rainWet * turfW * (0.52 + 0.28 * storm));
                curRough = mix(curRough, clamp(curRough * 0.72, 0.42, 0.80), rainWet * turfW * 0.55);
            }
        }

        if (snowDust > 0.005 && nonFrozen > 0.005) {
            // Progressive snow dusting: frost grass turf & road verges/pockets while
            // leaving warm damp muddy center road ruts peeking through (15960.jpg / 15963.jpg).
            const mat2 sRot = mat2(0.80, -0.60, 0.60, 0.80);
            vec2 sp = worldPos.xz;
            float snLo = cloud(sp * 0.28 + vec2(5.3, 2.1));
            float snHi = cloud((sRot * sp) * 1.15 + vec2(9.7, 4.3));
            float sn = 0.65 * snLo + 0.35 * snHi;

            // Grass / leaf turf catches rich snow blanket; upward cliffs catch frosted ledges.
            float turfSnow = clamp(wOrig + wLeaves, 0.0, 1.0)
                           * smoothstep(0.55, 0.85, baseN.y)
                           * (0.76 + 0.24 * smoothstep(0.25, 0.75, sn));
            float cliffSnow = wCliff * smoothstep(0.46, 0.78, curN.y + (sn - 0.48) * 0.28) * 0.78;

            // On roads: frost edges/verges (where grass meets road) & scattered side pockets,
            // keeping warm muddy ruts visible in the pure road center.
            float roadVerge = smoothstep(0.02, 0.45, wOrig + wLeaves);
            float roadPocket = smoothstep(0.62, 0.86, sn + (surfHeight - 0.5) * 0.24);
            float roadSnow = wRoad * smoothstep(0.75, 0.94, baseN.y)
                           * clamp(roadVerge * 0.88 + roadPocket * (0.28 + 0.22 * storm), 0.0, 0.88);
            // Darken exposed muddy center track slightly so warm brown mud contrasts with snow verges.
            float exposedMud = wRoad * (1.0 - roadSnow) * nonFrozen * snowDust;
            curAlb *= mix(vec3(1.0), vec3(0.84, 0.78, 0.70), exposedMud * 0.45);

            float rawSnow = clamp(turfSnow + cliffSnow + roadSnow, 0.0, 1.0) * nonFrozen;
            float snowAmt = clamp(rawSnow * snowDust * (0.78 + 0.22 * storm), 0.0, 0.92);
            if (snowAmt > 0.005) {
                vec3 snowCol = mix(vec3(0.73, 0.79, 0.88), vec3(0.83, 0.87, 0.94), sn)
                             * groundMacroTone(worldPos.xz * 0.6);
                curAlb = mix(curAlb, snowCol, snowAmt);
                curN = normalize(mix(curN, normalize(baseN + vec3(0.0, 0.26, 0.0)), snowAmt * 0.45));
                curRough = mix(curRough, 0.84, snowAmt);
            }
        }

        c1.rgb = curAlb;
        c2.rgb = groundEncodeOct(curN);
        c2.a = curRough;
    }
#endif
}
#endif

#if defined(REMASTER_GROUND)
void main() {
    vec2 cm = v1.xz * 100.;
#if REMASTER_LEAF
    vec2 uv = v1.xz / 4.;
    vec2 dx = dFdx(uv), dy = dFdy(uv);
#else
    float footprint = max(length(dFdx(cm)), length(dFdy(cm)));
#endif
    vec3 dpdx = dFdx(v1.xyz), dpdy = dFdy(v1.xyz);
    int area = int(grass.time.z);
    vec4 sFirst, sSecond;
    float sTotal;
    splatWeights(sFirst, sSecond, sTotal);
    float coverage = grassCoverage(area, sFirst, sSecond, sTotal);
    originalGround();
    int mode = int(grass.debug.x);
    if (mode == 4) {
        c1.rgb = vec3(1., .28, .015);
        return;
    }
    if (mode == 1 || grass.time.w == 0.) return;

    if (grass.sunny.w <= .5) {
        float mask = smoothstep(.15, .95, coverage);
        if (mask > 0.) {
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
    }
    if (grass.variation.w > 0.5) applyGroundTextures(area, sFirst, sSecond, sTotal, dpdx, dpdy);
}
#else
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
#endif
