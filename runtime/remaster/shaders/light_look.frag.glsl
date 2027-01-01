#include "light_common.glsl"
layout(set = 0, binding = 0) uniform sampler2D picture;     // the finished picture, before the HUD
layout(set = 0, binding = 1) uniform sampler2D sceneDepth;  // with the water on top
layout(set = 0, binding = 2) uniform sampler2D sunShare;    // light_sun.frag.glsl, before the water

float cell(vec2 p) {
    vec3 q = fract(p.xyx * .1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}
float noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    return mix(mix(cell(i), cell(i + vec2(1, 0)), f.x), mix(cell(i + vec2(0, 1)), cell(i + vec2(1, 1)), f.x), f.y);
}
// Static screen-space interleaved gradient noise: breaks up radial banding with zero temporal shimmer
float ign(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }

// 14-tap exponential-decay radial raymarch from uv toward screen-space sun position (pc.range.xy)
float sunShafts(vec2 uv, vec3 ray, bool sky, float metres, float isChar) {
    float cosTheta = max(0., dot(ray, pc.sun.xyz));
    if (cosTheta <= 0.05) return 0.;
    vec2 toSun = pc.range.xy - uv;
    float distUv = length(toSun);
    vec2 dir = distUv > 1e-4 ? toSun / distUv : vec2(0.);
    float marchLen = min(distUv, 0.55) * 0.85;
    vec2 stepUv = dir * (marchLen / 14.);
    float jitter = 0.25 + 0.75 * ign(gl_FragCoord.xy);
    float acc = 0., weight = 1., weightSum = 0.;
    for (int i = 0; i < 14; i++) {
        vec2 sUv = uv + stepUv * (float(i) + jitter);
        float inBounds = step(0., sUv.x) * step(0., sUv.y) * step(sUv.x, 1.) * step(sUv.y, 1.);
        acc += texture(sunShare, clamp(sUv, vec2(0.), vec2(1.))).a * inBounds * weight;
        weightSum += weight;
        weight *= 0.88;
    }
    float raw = acc / max(weightSum, 1e-4);
    float phase = 0.35 * pow(cosTheta, 3.) + 0.65 * pow(cosTheta, 10.);
    // Keep foreground characters/camera-adjacent grass readable; subtle halo on sky for clean crown edges
    float surfaceGain = sky ? 0.22 : mix(smoothstep(1.5, 8., metres), 0.55, isChar);
    return clamp(raw * phase * surfaceGain, 0., 1.);
}

// Colours and amounts picked by eye on real pictures of the game, in display space: noon first, dusk second
void main() {
    vec2 uv = gl_FragCoord.xy / vec2(textureSize(picture, 0));
    int view = int(floor(pc.range.w));
    float shaftsStrength = fract(pc.range.w) / 0.45;
    // (no conversion: what the game keeps in this picture is already what the screen shows, whatever its format says)
    vec3 original = texelFetch(picture, ivec2(gl_FragCoord.xy), 0).rgb;
    if (view == 0 && pc.eye.w <= 0. && shaftsStrength <= 0.) {
        colour = vec4(clamp(original + (cell(gl_FragCoord.xy) - .5) / 255., 0., 1.), 1);
        return;
    }
    vec3 c = original;
    float depth = texture(sceneDepth, uv).r;
    float dusk = pc.sun.w, rain = pc.fog.w, much = mix(.8, 1., dusk);
    bool painterlySky = pc.range.z > 0.;
    float hazeScale = abs(pc.range.z);
    bool sky = isSky(depth);
    vec4 info = (sky && view == 0) ? vec4(0.) : texelFetch(sunShare, ivec2(gl_FragCoord.xy), 0);
    vec3 p = world(uv, sky ? .5 : depth), ray = normalize(p - pc.eye.xyz);
    float metres = sky ? -1. : distance(p, pc.eye.xyz);

    // The air towards the horizon and above
    float facing = pow(max(0., dot(ray, pc.sun.xyz)), 4.);
    vec3 light = mix(vec3(1, .99, .90), vec3(1, .87, .61), dusk);
    vec3 rim = mix(mix(vec3(.83, .92, .95), vec3(.98, .56, .36), dusk), light, facing * .86);
    float covered = sky ? 0. : step(.02, abs(metres - info.b) / max(metres, 1.));  // water, effects: not the paint below

    float patches = 1.;
    if (pc.eye.w > 0. || (view > 0 && view != 7)) {
        if (sky) {
            vec3 air = mix(rim, mix(vec3(.18, .46, .79), vec3(.35, .29, .49), dusk), 1. - exp(-4.8 * clamp(ray.y, 0., 1.)));
            // The game's clouds stay: only the blue (noon) or the height (dusk) is tinted
            vec3 day = mix(c, air, .52);
            day = mix(day, c * vec3(1.02, 1., .985), smoothstep(.62, .80, c.r));
            float l = dot(c, vec3(.24, .66, .1));
            vec3 evening = mix(c, air * (.62 + .62 * l), .62 * smoothstep(-.02, .22, ray.y));
            evening = mix(evening, c * vec3(1.05, .93, .90), .55 * smoothstep(.62, .86, l));
            vec3 baseSky = mix(mix(day, evening, dusk), c, rain);
            if (painterlySky) {
                float elev = clamp(ray.y, 0., 1.);
                float cMax = max(c.r, max(c.g, c.b));
                float cMin = min(c.r, min(c.g, c.b));
                float chroma = cMax - cMin;

                // Static world-ray dome coordinates (zero time dependency -> 100% still-mode deterministic)
                vec2 skyP = ray.xz / (elev + .26);
                float n0 = noise(skyP * 1.85);
                float n1 = noise(skyP * 4.10 + vec2(17.3, 9.1));
                float nSun = noise(skyP * 1.85 + pc.sun.xz * .18);
                float sunRelief = clamp((n0 - nSun) * 2.2 + (n1 - .5) * .45, -1., 1.);

                // Enrich clean horizon-to-zenith gradient on clear sky pixels
                vec3 zenithRich = mix(vec3(.16, .49, .86), vec3(.32, .26, .48), dusk);
                vec3 horizClean = mix(vec3(.84, .93, .97), vec3(.98, .60, .40), dusk);
                vec3 gradSky = mix(horizClean, zenithRich, 1. - exp(-4.4 * elev));
                float clearMask = smoothstep(.10, .28, chroma) * (1. - rain) * smoothstep(.01, .14, elev);
                vec3 painted = mix(baseSky, mix(baseSky, gradSky, .34), clearMask);

                // Subtle warm solar aureole around the sun direction (suppressed below horizon & in storms)
                float cosSun = max(0., dot(ray, pc.sun.xyz));
                float sunUp = smoothstep(-.04, .10, pc.sun.y);
                float aureole = (.11 * pow(cosSun, 5.) + .18 * pow(cosSun, 22.)) * (1. - rain * .88) * sunUp;
                vec3 aureoleCol = mix(vec3(1., .96, .84), vec3(1., .76, .44), dusk);
                painted += aureoleCol * aureole * (1. - painted * .55);

                // Painterly cumulus cloud relief strictly inside real game cloud silhouettes
                // (preserves night/twilight dark zenith and stars; sculpts warm ivory tops & cool periwinkle bellies)
                float cloudMask = (1. - smoothstep(.08, .25, chroma)) * smoothstep(.38, .65, l) * smoothstep(.015, .09, elev);
                float billowLit = clamp(smoothstep(.50, .83, l) + .16 * sunRelief + .10 * (elev - .20) + .08 * pow(cosSun, 3.), 0., 1.);
                float sculpt = smoothstep(.16, .86, billowLit);
                vec3 cloudBelly = mix(vec3(.60, .72, .88), vec3(.52, .45, .64), dusk);
                vec3 cloudCrest = mix(vec3(1.0, .98, .91), vec3(1.0, .87, .71), dusk);
                vec3 cumulus = mix(cloudBelly, cloudCrest, sculpt);
                vec3 cloudTarget = mix(painted, cumulus * mix(.86, 1.04, sculpt), .56);
                painted = mix(painted, cloudTarget, cloudMask * (1. - rain));

                // Brooding thunderstorm / blizzard anvil cloud depth during rain/storms
                if (rain > .001) {
                    float anvil = smoothstep(.20, .80, n0 * .64 + n1 * .36);
                    float bellyDepth = (1. - anvil) * smoothstep(.02, .26, elev);
                    vec3 stormDeep = vec3(.20, .26, .38);
                    vec3 stormRidge = vec3(.47, .54, .66);
                    vec3 stormHorizon = vec3(.42, .49, .59);
                    vec3 stormGrad = mix(stormHorizon, mix(stormDeep, stormRidge, anvil), smoothstep(.0, .22, elev));
                    vec3 stormTint = mix(c * vec3(.80, .86, .97), stormGrad * (.58 + .72 * l), .54);
                    stormTint = mix(stormTint, stormDeep * (.65 + .55 * l), .28 * bellyDepth);
                    stormTint += vec3(.045, .055, .075) * anvil * smoothstep(.42, .78, l) * smoothstep(.04, .22, elev);
                    painted = mix(painted, stormTint, rain);
                }
                c = painted;
            } else {
                c = baseSky;
            }
        } else {
            float l = dot(c, vec3(.24, .66, .1));
            if (info.g < .5 && covered < .5) {
                // Dusk: the low sun only reaches the meadow in patches
                float open = 1.;
                if (dusk > 0.) {
                    vec2 w = p.xz - p.y * pc.sun.xz / max(.2, pc.sun.y) + vec2(224, 1176);
                    open = 1. - dusk * .7 * (1. - smoothstep(.12, .46, noise(w / 28.) + .18 * noise(w / 8.)));
                }
                float sunlit = info.r * open;
                patches = open;
                // Shade is a cool colour, not a dark one
                vec3 shade = mix(vec3(.036, .092, .14) + l * vec3(.46, .80, .96), vec3(.14, .13, .209) + l * vec3(.62, .68, .84), dusk);
                vec3 dyed = mix(c, shade, mix(.44, .69, dusk));
                dyed.g += .07 * (c.g - c.r);
                dyed += (1. - dusk) * vec3(-.010, .014, .018) * (1. - smoothstep(.19, .39, l));
                // (the violet in the low sun makes green grass golden, but bare earth and brick pink: less of it there)
                float green = smoothstep(.58, .78, c.g / max(c.r, .01));
                vec3 beam = c * mix(vec3(1.01, 1.025, .95), mix(vec3(.97, 1.10, 1.35), vec3(1.11, 1.04, 1.15), green), dusk);
                beam += dusk * vec3(.05, .014 + .02 * (1. - green), mix(.055, .115, green)) * smoothstep(.19, .54, l);
                c = mix(c, mix(dyed * (1. - .53 * info.r * (1. - open)), beam, sunlit), much);
                // (bright colours are held back a little, snow stays white)
                float white = smoothstep(.70, .86, min(original.r, min(original.g, original.b))) * (1. - dusk);
                c = mix(c, original, white);
                vec3 peak = max(vec3(0), c - .83) * (1. - white);
                c += peak / (1. + peak * 5.) - peak;
            }
            // Air: a little close by, then layer by layer; thicker in low ground
            float d = metres * hazeScale;
            float low = (1. - smoothstep(28., 72., p.y)) * smoothstep(20., 160., d);
            float close = (1. - exp(-max(0., d - 8.) / 85.)) * (.04 + mix(.20, .28, dusk) * much);
            float haze = 1. - (1. - close) * exp(-d * (.00084 + mix(.00135, .00096, dusk) * much) - low * much * mix(.36, .26, dusk));
            vec3 veil = mix(mix(vec3(.47, .63, .805), vec3(.57, .49, .595), dusk), rim, .23 * facing + .14 * low);
            if (d > 510.) {
                // (land: a high mountain far away stays pale, it would stand in the deep blue of the sky above it)
                vec3 air = mix(rim, mix(vec3(.18, .46, .79), vec3(.35, .29, .49), dusk), 1. - exp(-4.8 * clamp(ray.y, 0., mix(.12, .4, dusk))));
                veil = mix(veil, air, .85 * smoothstep(510., 2240., d));
            }
            haze = min(haze, .9);  // (never a flat shape)
            if (painterlySky && covered < .5) {
                // Multi-band valley/mountain aerial perspective (200-1800 m) without washing out nearby subjects
                float midBand = smoothstep(200., 620., metres);
                float farBand = smoothstep(560., 1800., metres);
                float valleyMist = (1. - smoothstep(30., 95., p.y)) * midBand;
                float alpinePeak = smoothstep(80., 230., p.y) * farBand;
                vec3 midCool = mix(vec3(.49, .68, .88), vec3(.58, .50, .66), dusk);
                vec3 farAlpine = mix(vec3(.40, .63, .90), vec3(.52, .45, .68), dusk);
                vec3 valleyGlow = mix(vec3(.74, .86, .94), vec3(.86, .64, .54), dusk);
                vec3 bandedVeil = mix(veil, midCool, .38 * midBand * (1. - rain));
                bandedVeil = mix(bandedVeil, farAlpine, .46 * farBand * (1. - rain));
                bandedVeil = mix(bandedVeil, valleyGlow, .26 * valleyMist * (1. - rain));
                float peakClarity = 1. - .16 * alpinePeak * (1. - rain);
                veil = bandedVeil;
                haze = clamp((haze + (.055 * midBand + .075 * farBand + .05 * valleyMist) * (1. - rain)) * peakClarity, 0., .88);
            }
            if (covered > .5) {
                // Water keeps its own colours: a little tint far out and much less air than the land
                float far = smoothstep(40., 260., metres);
                c = mix(c, mix(vec3(.30, .62, .79), vec3(.70, .52, .48), dusk), mix(.37, .6, dusk) * much * far * (1. - rain));
                veil = mix(mix(vec3(.47, .63, .805), vec3(.57, .49, .595), dusk), rim, .42);
                haze = mix(haze, far * (.08 + .49 * smoothstep(325., 1200., metres)), 1. - rain);
            }
            vec3 stormFog = painterlySky ? mix(pc.fog.rgb, vec3(.32, .39, .50), .28) : pc.fog.rgb;
            veil = mix(veil, stormFog, .7 * rain);
            c = mix(c, veil, haze);
        }
    }
    // (the light fades in and out with the time of day. +-half a step of 8 bits: no bands in the far air)
    c = mix(original, c, view > 0 ? 1. : pc.eye.w);
    float shaftMask = 0.;
    if (shaftsStrength > 0.) {
        shaftMask = clamp(sunShafts(uv, ray, sky, metres, info.g) * shaftsStrength, 0., 1.);
        vec3 shaftCol = mix(vec3(1., .97, .88), vec3(1., .82, .50), dusk);
        vec3 shaftAdd = shaftCol * (shaftMask * .42);
        c = c + shaftAdd * (1. - c * .65);
    }
    if (view == 1) c = vec3(info.r);
    if (view == 2) c = vec3(sky ? 1. : fract(metres / 50.));
    if (view == 3) c = vec3(info.g);
    if (view == 4) c = vec3(covered);
    if (view == 5) c = original;
    if (view == 6) c = vec3(patches);
    if (view == 7) c = vec3(shaftMask);
    if (view == 0) c += (cell(gl_FragCoord.xy) - .5) / 255.;
    colour = vec4(clamp(c, 0., 1.), 1);
}
