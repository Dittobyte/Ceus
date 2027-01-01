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

// Colours and amounts picked by eye on real pictures of the game, in display space: noon first, dusk second
void main() {
    vec2 uv = gl_FragCoord.xy / vec2(textureSize(picture, 0));
    int view = int(pc.range.w);
    // (no conversion: what the game keeps in this picture is already what the screen shows, whatever its format says)
    vec3 original = texelFetch(picture, ivec2(gl_FragCoord.xy), 0).rgb;
    if (view == 0 && pc.eye.w <= 0.) {
        colour = vec4(clamp(original + (cell(gl_FragCoord.xy) - .5) / 255., 0., 1.), 1);
        return;
    }
    vec3 c = original;
    float depth = texture(sceneDepth, uv).r;
    float dusk = pc.sun.w, rain = pc.fog.w, much = mix(.8, 1., dusk);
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
    if (sky) {
        vec3 air = mix(rim, mix(vec3(.18, .46, .79), vec3(.35, .29, .49), dusk), 1. - exp(-4.8 * clamp(ray.y, 0., 1.)));
        // The game's clouds stay: only the blue (noon) or the height (dusk) is tinted
        vec3 day = mix(c, air, .52);
        day = mix(day, c * vec3(1.02, 1., .985), smoothstep(.62, .80, c.r));
        float l = dot(c, vec3(.24, .66, .1));
        vec3 evening = mix(c, air * (.62 + .62 * l), .62 * smoothstep(-.02, .22, ray.y));
        evening = mix(evening, c * vec3(1.05, .93, .90), .55 * smoothstep(.62, .86, l));
        c = mix(mix(day, evening, dusk), c, rain);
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
        float d = metres * pc.range.z;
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
        if (covered > .5) {
            // Water keeps its own colours: a little tint far out and much less air than the land
            float far = smoothstep(40., 260., metres);
            c = mix(c, mix(vec3(.30, .62, .79), vec3(.70, .52, .48), dusk), mix(.37, .6, dusk) * much * far * (1. - rain));
            veil = mix(mix(vec3(.47, .63, .805), vec3(.57, .49, .595), dusk), rim, .42);
            haze = mix(haze, far * (.08 + .49 * smoothstep(325., 1200., metres)), 1. - rain);
        }
        veil = mix(veil, pc.fog.rgb, .7 * rain);
        c = mix(c, veil, haze);
    }
    if (view == 1) c = vec3(info.r);
    if (view == 2) c = vec3(sky ? 1. : fract(metres / 50.));
    if (view == 3) c = vec3(info.g);
    if (view == 4) c = vec3(covered);
    if (view == 5) c = original;
    if (view == 6) c = vec3(patches);
    // (the light fades in and out with the time of day. +-half a step of 8 bits: no bands in the far air)
    c = mix(original, c, view > 0 ? 1. : pc.eye.w);
    if (view == 0) c += (cell(gl_FragCoord.xy) - .5) / 255.;
    colour = vec4(clamp(c, 0., 1.), 1);
}
