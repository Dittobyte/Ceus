#version 460
#include "common.glsl"

// Texture indices follow the first use in each translated fragment shader.
#if REMASTER_VARIANT == 48 || REMASTER_VARIANT == 112 || REMASTER_VARIANT == 120 || REMASTER_VARIANT == 248
#define CLOUD 7
#if REMASTER_VARIANT == 248
#define DIFFUSE 9
#define SCENE 10
#define SSR 8
#else
#define DIFFUSE 8
#if REMASTER_VARIANT != 48
#define SCENE 9
#endif
#endif
#elif REMASTER_VARIANT == 118 || REMASTER_VARIANT == 124 || REMASTER_VARIANT == 382
#define CLOUD 10
#define DIFFUSE 7
#define SCENE 8
#elif REMASTER_VARIANT == 230 || REMASTER_VARIANT == 254
#define CLOUD 11
#define DIFFUSE 7
#define SCENE 9
#define SSR 8
#elif REMASTER_VARIANT == 308 || REMASTER_VARIANT == 316
#define CLOUD 9
#define DIFFUSE 7
#else
#error Unknown water program
#endif

layout(location = 0) in vec4 uv;
layout(location = 1) in vec4 world;
layout(location = 2) in vec4 normal;
layout(location = 3) in vec4 tangent;
layout(location = 4) in vec4 clip;
layout(location = 0) out vec4 color;
layout(location = 1) out vec4 additional;

layout(std140, set = 1, binding = 3) uniform Lighting { vec4 light[154]; };
layout(std140, set = 1, binding = 4) uniform Camera { vec4 camera[20]; };
layout(std140, set = 1, binding = 5) uniform Shadow { mat4 cascade[4]; };
layout(std140, set = 1, binding = 7) uniform Material { vec4 material[34]; };
layout(std140, set = 1, binding = 8) uniform Surface { vec4 surface[45]; };
layout(std140, set = 1, binding = 18) uniform RScale { vec4 scale[66]; };
layout(set = 1, binding = 32) uniform sampler2D flowMap;
layout(set = 1, binding = 35) uniform sampler2D sceneDepth;
layout(set = 1, binding = 37) uniform samplerCube specularProbe;
layout(set = 1, binding = 32 + CLOUD - 1) uniform sampler2DArray shadowMap;
layout(set = 1, binding = 32 + CLOUD) uniform sampler2D cloudMap;
layout(set = 1, binding = 32 + DIFFUSE) uniform samplerCube diffuseProbe;
#ifdef SSR
layout(set = 1, binding = 32 + SSR) uniform sampler2D screenReflection;
#endif
#ifdef SCENE
layout(set = 1, binding = 32 + SCENE) uniform sampler2D sceneColor;
#endif
layout(constant_id = 31) const uint ALPHA_FUNC = 0u;

vec2 sampleUV(vec2 p, int slot) {
    // Unscaled material maps can tile beyond the first UV square.
    vec2 extent = scale[1 + slot].zw;
    return extent == vec2(1.) ? p : min(p, vec2(1.)) * extent;
}

void outputWater(vec3 rgb, float alpha) {
    color = vec4(max(rgb, vec3(0.)), alpha);
    additional = vec4(1.0 - alpha, 0.0, 0.0, 0.0);
    if (ALPHA_FUNC != 0u) {
        float ref = scale[65].y;
        bool pass = ALPHA_FUNC == 2u ? alpha < ref : ALPHA_FUNC == 3u ? alpha == ref :
                    ALPHA_FUNC == 4u ? alpha <= ref : ALPHA_FUNC == 5u ? alpha > ref :
                    ALPHA_FUNC == 6u ? alpha != ref : ALPHA_FUNC == 7u && alpha >= ref;
        if (!pass) discard;
    }
}

float sceneFog(vec3 toEye) {
    vec4 limits = light[64];
    vec2 d = vec2(length(toEye), abs(toEye.y));
    vec2 ramp = clamp((d - limits.xz) / max(limits.yw - limits.xz, vec2(.0001)), 0., 1.);
    return min(1., ramp.x + ramp.y) * light[63].a;
}

vec3 probeScale() {
    return light[149].rgb * (light[149].a * light[62].x);
}

Water waterLight() {
    Water w;
    w.shallow = frame.shallow.rgb;
    w.deep = frame.deep.rgb;
    w.foam = frame.foam.rgb;
    w.shoreAlpha = frame.shallow.w;
    w.deepAlpha = frame.deep.w;
    w.foamWidth = frame.foam.w;
    w.halfDepth = frame.look.x;
    w.shimmer = frame.look.y;
    w.reflection = frame.look.z;
    int category = clamp(int(material[23].z), 0, 7);
    vec3 dir = -light[73].xyz;
    w.sunDir = dir * inversesqrt(max(dot(dir, dir), 1e-8));
    w.sun = light[36 + category].rgb;
    vec3 diffuse = textureLod(diffuseProbe, vec3(0, 1, 0), 0.).rgb;
    vec3 tint = mix(light[150].rgb, light[152].rgb, light[152].w);
    // The irradiance cube needs the diffuse 1/pi factor. The secondary
    // directional colour describes shade and is not another sky light.
    w.ambient = diffuse * tint * probeScale() * .31830989;
    return w;
}

// The depth copy is smaller than the viewport. Gather once and measure all
// four depths from the water plane at their own texel centres. A sloping
// beach then gives the same gradient at native and scaled resolutions.
float bedDepth(vec2 screen, float surfaceZ, float height, float px, out float gap, out float steep) {
    vec2 st = sampleUV(screen, 3);
    vec2 texel = st * vec2(textureSize(sceneDepth, 0));
    vec2 f = fract(texel - .5);
    vec2 stepXY = vec2(dFdx(texel.x), dFdy(texel.y));
    vec2 perTexel = sign(stepXY) / max(abs(stepXY), vec2(1e-6));
    vec2 dz = perTexel * vec2(dFdx(surfaceZ), dFdy(surfaceZ));
    vec4 waterZ = surfaceZ - dot(f, dz) + vec4(0., dz.x, dz.y, dz.x + dz.y);
    vec4 z = textureGather(sceneDepth, st).wzxy;
    vec4 d = (waterZ - z) * height / max(z + camera[10].z, vec4(1e-8));
    d = mix(d, vec4(50.), lessThanEqual(z, vec4(0.)));
    vec4 spatial = vec4(1.-f.x, f.x, 1.-f.x, f.x) * vec4(1.-f.y, 1.-f.y, f.y, f.y);
    // A grazing view can stretch a depth texel over several metres. Keep
    // foreground rejection local even then.
    float support = clamp(px * length(perTexel), .025, .06);
    // Exclude foreground samples before choosing the nearest depth group.
    vec4 valid = smoothstep(-support, 0., d);
    // A distant bed seen past a foreground silhouette is not a waterline.
    // Reject the mixed texel between them, even when it happens to land
    // exactly at the surface. A tracked body still gets its own collar.
    bool silhouette = any(lessThan(d, vec4(-support))) &&
                      any(greaterThan(d, vec4(1.5*support)));
    if (silhouette) valid *= smoothstep(0., support, d);
    vec4 score = valid * spatial;
    vec2 best = score.y > score.x ? vec2(d.y, score.y) : vec2(d.x, score.x);
    vec2 other = score.w > score.z ? vec2(d.w, score.w) : vec2(d.z, score.z);
    float centre = best.y >= other.y ? best.x : other.x;
    float range = max(3.*support, .12 + .12 * abs(centre));
    vec4 same = 1. - smoothstep(range, 2.*range, abs(d-centre));
    vec4 weights = score * same;
    float depth = dot(d, weights) / max(dot(weights, vec4(1.)), 1e-6);
    // Differences span a whole depth texel, even on a 4K target. Avoid
    // using the far side of a silhouette to estimate the beach slope.
    d = mix(vec4(depth), d, same * valid);
    vec2 delta = vec2(mix(d.y-d.x, d.w-d.z, f.y), mix(d.z-d.x, d.w-d.y, f.x));
    // Neighbouring depths can round to the same value on flat sand. Use
    // a six-texel slope for the bank, keeping the short slope at cliffs.
    if (depth < .2 && !silhouette) {
        vec4 bankZ = vec4(textureLodOffset(sceneDepth, st, 0., ivec2(-3, 0)).r,
                          textureLodOffset(sceneDepth, st, 0., ivec2( 3, 0)).r,
                          textureLodOffset(sceneDepth, st, 0., ivec2(0, -3)).r,
                          textureLodOffset(sceneDepth, st, 0., ivec2(0,  3)).r);
        vec4 plane = surfaceZ + 3.*vec4(-dz.x, dz.x, -dz.y, dz.y);
        vec4 bank = (plane-bankZ)*height / max(bankZ+camera[10].z, vec4(1e-8));
        if (all(lessThan(abs(bank-depth), vec4(.12))))
            delta = mix((bank.yw-bank.xz)/6., delta, smoothstep(.09, .2, depth));
    }
    gap = shoreGap(max(depth, 0.), dFdx(world.xz)*perTexel.x, dFdy(world.xz)*perTexel.y, delta, steep);
    if (silhouette) gap = 1e6;
    if (max(best.y, other.y) < .001) {
        gap = 1e6;
        return 0.;
    }
    return max(depth, 0.);
}

// Coarse underwater geometry can end in a vertical step. Soften just the
// pigment over a metre of surface. Foam and bed light keep the true depth.
float pigmentDepth(vec3 ndc, float height, float depth, float halfDepth) {
#ifdef WATER_FAST
    return depth;
#else
    vec3 uvz = vec3(ndc.xy * vec2(.5, -.5) + .5, ndc.z);
    vec3 dx = dFdx(uvz) / max(length(dFdx(world.xz)), .001);
    vec3 dy = dFdy(uvz) / max(length(dFdy(world.xz)), .001);
    float distance = length(camera[19].xz-world.xz);
    if (!LAYER(1) || height < .05 || distance > 100.)
        return depth;
    float limit = halfDepth * 3.;
    float sum = min(depth, limit);
    float weight = 1.;
    vec2 deeper = vec2(0.);
    // Spiral of samples in the tangent plane. Project the water depth at
    // each tap before rejecting pixels above the water (piers and banks).
    vec2 tap = vec2(.17, .09);
    for (int i = 0; i < 12; ++i) {
        vec3 q = uvz + dx*tap.x + dy*tap.y;
        float z = textureLod(sceneDepth, sampleUV(clamp(q.xy,0.,1.),3), 0.).r;
        float d = (q.z-z)*height / max(z+camera[10].z, 1e-8);
        float valid = smoothstep(.10, .52, d);
        sum += clamp(d, 0., limit)*valid;
        weight += valid;
        // A post or a submerged rock can sit well above the nearby bed.
        // Use only neighbours too far below it to be a gentle beach.
        float below = smoothstep(.38, .85, d-depth);
        deeper += below * vec2(clamp(d,0.,limit), 1.);
        tap = mat2(-.7374, .6755, -.6755, -.7374) * tap * 1.17;
    }
    float object = smoothstep(.35, 3.7, deeper.y);
    float smoothDepth = mix(min(depth,limit), sum/weight, smoothstep(.12, .65, depth));
    float surroundingBed = deeper.x / max(deeper.y, .001);
    smoothDepth = mix(smoothDepth, surroundingBed, .8*object);
    return mix(smoothDepth, min(depth,limit), smoothstep(60., 100., distance));
#endif
}

// Flow maps encode the direction of travel in the mesh UV basis.
// A neutral map (including an 8-bit midpoint) leaves the pond drift alone.
vec2 current() {
    vec2 flow = texture(flowMap, sampleUV(vec2(uv.x, 1.-uv.y), 0)).rg * 2. - 1.;
    if (dot(flow,flow) < .0001) return vec2(0.);
    vec2 speed = flow * vec2(material[26].w, material[27].x) * material[27].y;
    vec3 across = cross(normal.xyz, tangent.xyz) * tangent.w;
    vec2 velocity = tangent.xz * speed.x + across.xz * speed.y;
    return velocity / max(.025, length(velocity)) * min(length(flow), 1.);
}

vec3 reflectionColor(vec3 eye, vec3 n, vec2 screen, float px) {
    vec3 r = reflect(-eye, n);
    vec2 cs = light[130].yz;
    r.xz = vec2(dot(cs, r.xz), cs.y*r.x - cs.x*r.z);
    vec3 tint = mix(light[151].rgb, light[153].rgb, light[153].w);
    float lod = max(0., log2(max(px, .001) * float(textureSize(specularProbe, 0).x)));
    vec3 reflected = textureLod(specularProbe, r, lod).rgb * tint * probeScale();
#ifdef SSR
    // The planar pass can be empty away from the sea or near screen edges.
    vec2 st = screen + n.xz * material[30].xy;
    vec2 margin = min(st, 1.-st);
    float edge = smoothstep(0., .03, min(margin.x, margin.y));
    vec3 ssr = textureLod(screenReflection, sampleUV(clamp(st, 0., 1.), SSR), 0.).rgb;
    float coverage = smoothstep(0., .02, max(ssr.r, max(ssr.g, ssr.b)));
    reflected = mix(reflected, ssr, coverage * edge * light[131].x);
#endif
    // The game supplies HDR radiance, including a very bright sky. Bound
    // its contribution by luminance so it keeps its hue at grazing angles.
    float luminance = dot(reflected, vec3(.299,.587,.114));
    float shoulder = mix(1.45, 5., smoothstep(.025, .16, eye.y));
    return reflected * vec3(.58,.94,1.17) / (1. + shoulder*luminance);
}

// The scene copy already contains shadows. Only mask the light we add to
// the bed. Hard shadow edges on the surface would break up the paint.
float sunAtBed(vec3 bed, vec3 sunDir) {
    if (material[33].y <= 0.) return 1.;
    float distanceToBed = length(camera[19].xyz - bed);
    vec4 clouds = light[90];
    vec2 cloudUV = bed.xz * clouds.xy + clouds.zw;
    float cloud = textureLod(cloudMap, sampleUV(cloudUV, CLOUD), 0.).r;
    float sky = mix(1., cloud, light[82].w * (1. - smoothstep(light[91].x,
                    max(light[91].x+.001, light[91].y), distanceToBed)));
#ifdef WATER_FAST
    // The bed colour already carries local shadowing.
    return sky;
#else
    float d = distanceToBed / max(light[101].x, .001);
    if (d >= 1. || light[101].w < 1.) return sky;
    vec3 splits = step(light[102].xyz, vec3(d));
    int layer = min(int(splits.x + splits.y + splits.z), int(light[101].w)-1);
    vec4 clipLight = cascade[layer] * vec4(bed, 1.);
    vec3 q = clipLight.xyz / max(clipLight.w, .0001);
    vec2 st = q.xy * vec2(.5, -.5) + .5;
    vec4 depths = textureGather(shadowMap, vec3(sampleUV(st, CLOUD - 1), layer));
    float bias = light[52 + clamp(int(material[23].z), 0, 7)].x / max(sunDir.y, .1);
    float lit = dot(step(depths, vec4(q.z + bias)), vec4(.25));
    float edge = max(d, length(q.xy));
    return sky * mix(lit, 1., pow(min(edge, 1.), max(light[101].y, .001)));
#endif
}

vec3 bedGlow(Water w, vec3 toEye, float depth, float t, float px) {
    if (!LAYER(7) || depth >= 2.1 || toEye.y <= .001 || px >= .16) return vec3(0.);
    vec3 bed = world.xyz - toEye * (depth / toEye.y);
    float fade = smoothstep(0., .09, depth) * (1. - smoothstep(.35, 2.1, depth));
    fade *= (1. - smoothstep(.04, .16, px)) * smoothstep(0., .45, w.sunDir.y);
    float pattern = bedLight(bed.xz + depth*w.sunDir.xz, t, frame.look2.y);
    return w.sun * (frame.look.w * pattern * fade * sunAtBed(bed, w.sunDir));
}

float bodyGap(vec2 p) {
    float gap = 1e6;
    if (frame.time.w > 0.) {
        for (int i = 0; i < frame.body.length(); ++i) {
            vec4 b = frame.body[i];
            if (b.z <= 0.) break; // Contacts are packed nearest first.
            if (abs(world.y - b.w) < .5)
                gap = min(gap, abs(length(p - b.xy) - b.z));
        }
    }
    return gap;
}

void main() {
    int debug = int(frame.look2.z);
    vec2 p = world.xz;
    vec3 toEye = camera[19].xyz - world.xyz;
    vec3 eye = normalize(toEye);
    vec3 ndc = clip.xyz / clip.w;
    vec2 screen = ndc.xy * vec2(.5, -.5) + .5;
    float px = max(.0001, .5 * length(fwidth(p)));
    float gap, steep;
    float depth = bedDepth(screen, ndc.z, toEye.y, px, gap, steep);
    float contact = 1e6;
    if (LAYER(2) || debug == 4) {
        contact = bodyGap(p);
        // A visible steep contact can still be a rock or an untracked leg.
        contact = min(contact, gap + (1.-steep) * 2. * frame.foam.w);
    }
    float t = 4096. - abs(4096. - frame.time.x);
    Water w = waterLight();
    w.flow = current();
    // Keep strokes from filling the foreground at close camera distances.
    w.shimmer *= smoothstep(3., 10., length(toEye));
    vec3 ring = vec3(0.);
    if (LAYER(6) && frame.time.w > 0. && px < .16) {
        for (int i = 0; i < frame.ring.length(); ++i)
            ring += ringWave(frame.ring[i], p, frame.time.x);
        ring *= 1. - smoothstep(.04, .16, px);
    }
    vec3 mirrored = vec3(0.);
    vec3 n = vec3(0., 1., 0.);
    if ((LAYER(5) && eye.y < .62) || debug == 5 || debug == 6) {
        n = waterNormal(p, t, ring);
        n = normalize(mix(n, vec3(0., 1., 0.), smoothstep(.12, .5, px)));
        mirrored = reflectionColor(eye, n, screen, px);
    }
    if (debug != 0) {
        vec3 view = vec3(1, 0, 1);
        if (debug == 2) view = vec3(mod(floor(p.x), 2.));
        if (debug == 3) view = vec3(min(depth / 3., 1.));
        if (debug == 4) view = vec3(min(min(gap, contact), 1.));
        if (debug == 5) view = n * .5 + .5;
        if (debug == 6) view = mirrored;
        outputWater(view, 1.);
        return;
    }

    float pigment = pigmentDepth(ndc, toEye.y, depth, w.halfDepth);
    float shoreFade = smoothstep(0., .01, depth);
    vec4 painted = paintWater(w, p, eye, pigment, gap, contact, ring, mirrored, t, px, shoreFade);
    // Ease open water back into the material's far tint before the vista.
    float farSea = smoothstep(120., 450., length(toEye.xz)) * .25;
    vec3 sea = surface[44].rgb * surface[7].rgb * (.62*w.sun + .75*w.ambient);
    painted.rgb = mix(painted.rgb, sea, farSea);
    float fog = sceneFog(toEye);
    painted.rgb = mix(painted.rgb, light[63].rgb, fog);
    vec3 glow = bedGlow(w, toEye, depth, t, px) * (1.-fog);
    glow *= 1. - smoothstep(.25, .75, pigment-depth);
#ifdef SCENE
    vec3 scene = textureLod(sceneColor, sampleUV(screen, SCENE), 0.).rgb;
    vec3 caustic = glow * (scene*.7 + vec3(.10, .22, .24));
    if (LAYER(1)) {
        vec3 tint = w.shallow*1.5 + .12;
        // The scene is already lit. Limit the extra green on bright sand.
        tint.g = min(tint.g, 1.);
        scene *= mix(vec3(1.), tint, smoothstep(0., .5, depth)*.36);
        scene *= mix(vec3(.97, 1.04, 1.10), vec3(1.), smoothstep(0., .11, depth));
    }
    // Add the lit crest after the bed tint so it stays pale in the shallows.
    scene += .26*mix(caustic, vec3(dot(caustic, vec3(.299,.587,.114))), .75);
    painted = vec4(mix(scene, painted.rgb, painted.a), 1.);
#else
    // Without a scene copy hardware blends the bed later. Compensate for
    // source alpha to add only the transmitted part of the light.
    painted.rgb += glow * (.25 * (1.-painted.a) / max(painted.a, .05));
#endif
#if REMASTER_VARIANT == 308 || REMASTER_VARIANT == 316 || REMASTER_VARIANT == 382
    painted.a *= normal.w;
#endif
    outputWater(painted.rgb, painted.a);
}
