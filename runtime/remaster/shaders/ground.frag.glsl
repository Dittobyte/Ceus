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
