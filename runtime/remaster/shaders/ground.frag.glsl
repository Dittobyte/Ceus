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
    if (area < 1 || area > 3) return 0.;
    if (area == 2) return (first.a + second.r) / total;
    if (area == 3) return first.b / total;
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
vec3 terrainBaseNormal() {
    vec4 scale = rscale[1];
    vec2 size = max(vec2(1), floor(vec2(textureSize(t0, 0).xy) * scale.zw / scale.xy + .5));
    vec2 uv = uvs((v0.xy * (size - 1.) + .5) / size, scale);
    return normalize(texture(t0, uv).rgb * 2. - 1.);
}

void applyGroundTextures(int area, vec4 first, vec4 second, float total, vec3 dpdx, vec3 dpdy) {
#if REMASTER_VARIANT != 165
    return;
#else
    if (total <= 0. || area < 1 || area > 3) return;
    float invTotal = 1.0 / total;
    float wCliff = 0.0, wSoil = 0.0, wGravel = 0.0, wSand = 0.0;
    float wMud = 0.0, wMossRock = 0.0;
    vec3 cliffTint = vec3(1.0);

    if (area == 1) {
        wCliff = (first.r + first.g) * invTotal;
        wGravel = second.b * invTotal;
        wSoil = second.a * invTotal;
        wMossRock = (first.b + first.a + second.r) * invTotal;
    } else if (area == 2) {
        wCliff = (first.r + first.g) * invTotal;
        // Mirelands slots 2, 5, 6 are all dark wet mire earth/mud (not bright Fieldlands sand-gravel).
        wMud = (first.b + second.g + second.b) * invTotal;
        cliffTint = vec3(1.04, 0.96, 0.88);
    } else if (area == 3) {
        wSand = second.b * invTotal;
    }

    vec3 baseN = terrainBaseNormal();
    // On Fieldlands steep grassy walls (baseN.y < 0.62), promote stretched grass
    // into crisp mossy rock so mountains are never half-new and half-stretched-old.
    float steepMoss = 0.0;
    if (area == 1 && wMossRock > 0.05 && baseN.y < 0.62) {
        steepMoss = smoothstep(0.62, 0.42, baseN.y) * wMossRock;
        wCliff += steepMoss;
    }

    float wRep = min(1.0, wCliff + wSoil + wGravel + wSand + wMud);
    if (wRep <= 0.001) return;
    float wOrig = max(0.0, 1.0 - wRep);

    vec3 worldPos = v1.xyz;
    float dist = distance(worldPos, grass.eye.xyz);

    // Sample only active replaced layers; accumulate both linear and height-modulated weights.
    GroundSample sCliff, sSoil, sGravel, sSand, sMud;
    float hwCliff = 0.0, hwSoil = 0.0, hwGravel = 0.0, hwSand = 0.0, hwMud = 0.0;
    if (wCliff > 0.004) {
        // World-space 25-60 m irregular zones: ~60% blocks (layer 0) on lower/rounder rock,
        // ~40% combined (layer 4) on steep high walls. Outside the change zone only one set is read.
        float zf = 0.50 * sin(worldPos.x * 0.085 + worldPos.z * 0.055 + 0.7 * sin(worldPos.z * 0.042 - worldPos.x * 0.031))
                 + 0.35 * cos(worldPos.z * 0.072 - worldPos.x * 0.061 + 0.6 * cos(worldPos.x * 0.038 + worldPos.z * 0.048))
                 + 0.15 * sin(worldPos.y * 0.11 + worldPos.x * 0.04);
        float steep = smoothstep(0.45, 0.15, abs(baseN.y));
        float zone = zf * 0.5 + 0.5 + 0.16 * (steep - 0.5);
        if (zone <= 0.48) {
            sCliff = groundSampleTriplanar(worldPos, dpdx, dpdy, baseN, 5.0, 0.0, dist);
        } else if (zone >= 0.62) {
            sCliff = groundSampleTriplanar(worldPos, dpdx, dpdy, baseN, 5.0, 4.0, dist);
        } else {
            GroundSample sBlk = groundSampleTriplanar(worldPos, dpdx, dpdy, baseN, 5.0, 0.0, dist);
            GroundSample sCmb = groundSampleTriplanar(worldPos, dpdx, dpdy, baseN, 5.0, 4.0, dist);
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
        }            if (groundCliffSculptEnabled(grass.variation.w))
                sculptCliffFace(worldPos, baseN, dist, int(grass.time.z + 0.5), wOrig, sCliff);

        hwCliff = wCliff * (0.28 + 0.72 * sCliff.height);
    }
    if (wSoil > 0.004) {
        sSoil = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, 2.5, 1.0, dist);
        hwSoil = wSoil * (0.28 + 0.72 * sSoil.height);
    }
    if (wGravel > 0.004) {
        sGravel = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, 2.5, 2.0, dist);
        hwGravel = wGravel * (0.28 + 0.72 * sGravel.height);
    }
    if (wSand > 0.004) {
        sSand = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, 3.0, 3.0, dist);
        hwSand = wSand * (0.28 + 0.72 * sSand.height);
    }
    if (wMud > 0.004) {
        sMud = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, 2.5, 5.0, dist);
        hwMud = wMud * (0.28 + 0.72 * sMud.height);
    }

    float hwOrig = wOrig * (0.28 + 0.72 * 0.48);
    float hwSum = hwCliff + hwSoil + hwGravel + hwSand + hwMud + hwOrig;
    if (hwSum <= 1e-5) return;
    float invHw = 1.0 / hwSum;

    // Height-modulated border blend so raised stones/pebbles peek through sand and soil.
    const float hMix = 0.55;
    float bCliff  = wCliff  > 0.004 ? mix(wCliff,  hwCliff  * invHw, hMix) : 0.0;
    float bSoil   = wSoil   > 0.004 ? mix(wSoil,   hwSoil   * invHw, hMix) : 0.0;
    float bGravel = wGravel > 0.004 ? mix(wGravel, hwGravel * invHw, hMix) : 0.0;
    float bSand   = wSand   > 0.004 ? mix(wSand,   hwSand   * invHw, hMix) : 0.0;
    float bMud    = wMud    > 0.004 ? mix(wMud,    hwMud    * invHw, hMix) : 0.0;
    float bOrig   = wOrig   > 0.001 ? mix(wOrig,   hwOrig   * invHw, hMix) : 0.0;

    // Tighten the cliff-to-grass foot into an uneven height-following edge,
    // keeping a gentle soft transition at the grass boundary (no abrupt paint edge).
    if (wCliff > 0.004 && wOrig > 0.004 && (wSoil + wGravel + wSand + wMud) < 0.05) {
        float edge = wCliff + (sCliff.height - 0.48) * 0.34;
        float crisp = smoothstep(0.24, 0.54, edge) * smoothstep(0.0, 0.08, wCliff);
        float pair = bCliff + bOrig;
        bCliff = pair * crisp;
        bOrig = pair * (1.0 - crisp);
    }

    float bSum = bCliff + bSoil + bGravel + bSand + bMud + bOrig;
    float invB = 1.0 / max(bSum, 1e-5);
    bCliff *= invB; bSoil *= invB; bGravel *= invB; bSand *= invB; bMud *= invB; bOrig *= invB;

    vec3 outAlb = vec3(0.0);
    vec3 outN = vec3(0.0);
    float outRough = 0.0;
    if (bOrig > 0.001) {
        outAlb += c1.rgb * bOrig;
        outN += groundDecodeOct(c2.rgb) * bOrig;
        outRough += c2.a * bOrig;
    }
    if (bCliff  > 0.0) { outAlb += sCliff.albedo  * bCliff;  outN += sCliff.normal  * bCliff;  outRough += sCliff.rough  * bCliff; }
    if (bSoil   > 0.0) { outAlb += sSoil.albedo   * bSoil;   outN += sSoil.normal   * bSoil;   outRough += sSoil.rough   * bSoil; }
    if (bGravel > 0.0) { outAlb += sGravel.albedo * bGravel; outN += sGravel.normal * bGravel; outRough += sGravel.rough * bGravel; }
    if (bSand   > 0.0) { outAlb += sSand.albedo   * bSand;   outN += sSand.normal   * bSand;   outRough += sSand.rough   * bSand; }
    if (bMud    > 0.0) { outAlb += sMud.albedo    * bMud;    outN += sMud.normal    * bMud;    outRough += sMud.rough    * bMud; }

    c1.rgb = outAlb;
    c2.rgb = groundEncodeOct(outN);
    c2.a = outRough;

    // Canopy fallen-leaves carpet under standing trees (512x512 R8_UNORM map).
    // Bound to a 1x1 zero texture when CEUS_LEAF_CARPET=0 or unavailable -> exact 0 contribution.
    if (worldPos.x >= 0.0 && worldPos.x <= 1025.0 && worldPos.z >= 0.0 && worldPos.z <= 1025.0) {
        vec2 carpetUV = clamp(worldPos.xz / 1025.0, vec2(0.0), vec2(1.0));
        float carpetRaw = texture(groundLeafCarpet, carpetUV).r;
        if (carpetRaw > 0.01) {
            float surfaceAllow = clamp(wOrig + wSoil + 0.45 * wMud, 0.0, 1.0)
                               * smoothstep(0.56, 0.82, baseN.y);
            if (surfaceAllow > 0.01) {
                float carpetTile = area == 2 ? 1.50 : (area == 4 ? 1.55 : ((area == 3 || area == 5) ? 1.40 : 1.60));
                GroundSample sLeavesRaw = groundSamplePlanar(worldPos, dpdx, dpdy, baseN, carpetTile, 1.0, dist);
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
        float wDryMat = 0.0;
        float surfHeight = 0.5;
        float wLeaves = 0.0;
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
