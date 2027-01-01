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

// Pick the four neighbours once, in texel space. At a texel centre the
// sampler can round a coordinate up while fract() still sees the old cell.
// Gathering halfway between the centres keeps the footprint unambiguous.
vec4 gatherBed(vec2 texel, vec2 invSize, out vec2 f) {
    vec2 base = floor(texel-.5);
    f = texel-.5-base;
    return textureGather(sceneDepth,(base+1.)*invSize).wzxy;
}

float bankSample(vec2 texel, vec2 invSize) {
    vec2 f;
    vec4 z = gatherBed(texel,invSize,f);
    return mix(mix(z.x,z.y,f.x),mix(z.z,z.w,f.x),f.y);
}

// A centimetre on the water can be a tiny fraction of a world coordinate.
// Differentiate the camera ray on the local water plane, before adding
// the camera position. Keep the wave height supplied by the vertex shader.
struct WaterPixel {
    vec2 texel, perTexel, dx, dy, dz;
    vec3 toEye;
    float z;
};

WaterPixel waterPixel(vec2 screen, float surfaceZ) {
    WaterPixel v;
    vec2 st = sampleUV(screen, 3);
    vec2 size = vec2(textureSize(sceneDepth,0));
    v.texel = st * size;
    v.z = surfaceZ;
    v.toEye = camera[19].xyz-world.xyz;
    vec2 stepXY = vec2(dFdx(v.texel.x),dFdy(v.texel.y));
    v.perTexel = sign(stepXY)/max(abs(stepXY),vec2(1e-6));
    v.dx = dFdx(world.xz);
    v.dy = dFdy(world.xz);
    v.dz = vec2(dFdx(surfaceZ),dFdy(surfaceZ));
    // Preserve the game's projection for scaled copies and offset viewports.
    if (all(lessThan(abs(v.texel-gl_FragCoord.xy),vec2(.02)))) {
        v.texel = gl_FragCoord.xy;
        v.perTexel = vec2(1.);
        v.z = gl_FragCoord.z;
        vec3 right = vec3(camera[0].x,camera[1].x,camera[2].x);
        vec3 up = vec3(camera[0].y,camera[1].y,camera[2].y);
        vec3 forward = vec3(camera[0].w,camera[1].w,camera[2].w);
        vec2 extent = size*scale[4].zw;
        vec3 rx = right * (2./(extent.x*max(dot(right,right),1e-8)));
        vec3 ry = up * (-2./(extent.y*max(dot(up,up),1e-8)));
        vec2 offset = v.texel-.5*extent;
        vec3 ray = forward + rx*offset.x + ry*offset.y;
        if (ray.y < -.01 && v.toEye.y > .05) {
            float distance = -v.toEye.y/ray.y;
            vec2 slope = ray.xz/ray.y;
            v.toEye.xz = -ray.xz*distance;
            v.dx = (rx.xz-slope*rx.y)*distance;
            v.dy = (ry.xz-slope*ry.y)*distance;
            v.dz = vec2(rx.y,ry.y)*(-camera[11].z/v.toEye.y);
        }
    }
    return v;
}

#if REMASTER_VARIANT == 254 || REMASTER_VARIANT == 248 || REMASTER_VARIANT == 112
#define HAS_OCEAN
// Only the three open sea draws. Keep estuaries, canals and pools out even
// where their heights meet the sea. The last variant is shared with rivers.
float seaWeight(out vec2 wind) {
#if REMASTER_VARIANT == 254
    wind = vec2(.944,-.330);
    if (frame.time.z != 6.) return 0.;
    return 1.-smoothstep(1.,2.,abs(world.y-59.59));
#elif REMASTER_VARIANT == 248
    wind = vec2(.265,-.964);
    if (frame.time.z != 1.) return 0.;
    return 1.-smoothstep(2.,4.,abs(world.y-26.5));
#else
    wind = vec2(-.975,.222);
    if (frame.time.z != 3. || abs(material[27].z-1.)>.02 ||
        abs(material[28].z-100.)>.1) return 0.;
    return 1.-smoothstep(.75,2.,abs(world.y-25.));
#endif
}

// At grazing angles a short depth step behind a rock can project over
// several metres. Lose the foam gradually, leaving the surface lighting.
// The coloured bed already rejects shallow hits against deep neighbours.
float breakerVisibility(float up, float depth, float pigment) {
    float angle = smoothstep(.105,.34,up);
    float edge = smoothstep(.17,.52,pigment-depth);
    return angle*(1.-edge);
}

// 's' runs into land and 'u' along the crest. The periods fit a
// whole number of turns into the 8192-second clock.
void seaPaint(inout vec4 paint, Water w, vec2 p, float px, float depth, float contact, float visibility) {
    vec2 wind;
    float weight = seaWeight(wind)*(1.-smoothstep(.18,.64,px));
    if (weight <= 0. || depth <= .10) return;
    const float spacing = 12.;
    float s = dot(p,wind);
    float u = dot(p,vec2(-wind.y,wind.x));
    float clock = frame.time.x;
    float time = 6.2831853 * fract(clock / 32.);
    float turn = fract(clock / 8.);
    float bend = sin(.462*u-.23*s+time*2.);
    float chop = sin(1.42*u+.29*s-time*5.+1.82*bend);
    float tear = sin(.784*u+.62*s-time*3.+chop*.63);
    float crest = smoothstep(-.55,.83,sin(.39*u+.59*s-time*3.)+.51*tear);
    float set = .72+.28*sin(time+.19*u-.09*s);
    // A rolling, shaded stroke. A second, shorter swell deforms the
    // first so that bands of the same length do not cross the whole bay.
    float warp = .65*sin(.22*u+.31*s-time)+.21*bend+.063*chop;
    float wave = (s+warp)/spacing-turn;
    float q = (fract(wave+.5)-.5)*spacing;
    float peak = exp2(-q*q*1.08);
    float slope = sin(6.2831853*wave);
    float v = .46+.54*crest;
    float fade = smoothstep(.16,.66,depth);
    float sprayMask = (1.-smoothstep(.45,1.12,depth))*(1.-smoothstep(.057,.23,px))*fade;
    float spray = 0.;
    if (sprayMask > 0.) {
        float soft = .032+.78*px;
        float width = .018+.077*crest*set;
        float rim = 1.-smoothstep(width-soft,width+soft,abs(q));
        float tip = 1.-smoothstep(.01-soft,.01+soft,abs(q+.22+.072*tear));
        spray = (.37*rim+.16*tip*smoothstep(-.1,.6,-chop))*crest*set*sprayMask;
    }
    float face = (.155*peak-.072*slope)*v*fade;
    // Use the vertical water column for one incoming brush stroke.
    // Keep the thin existing bank lines and silhouettes independent.
    float bank = smoothstep(.10,.23,depth)*(1.-smoothstep(.42,1.21,depth));
    bank *= (1.-smoothstep(.034,.14,px))*smoothstep(.12,.25,contact);
    if (bank > 0.) {
        float d = depth*3.1-.69*s+.104*bend+.056*tear+.025*chop;
        float run = (fract(d/(spacing*.34)+turn*2.+.5)-.5)*(spacing*.34);
        float edge = .017+px*1.25;
        float widthBank = .035+.072*crest;
        float foam = 1.-smoothstep(widthBank-edge,widthBank+edge,abs(run));
        float lace = 1.-smoothstep(.027-edge,.027+edge,abs(run-.37-.11*chop));
        float white = (foam+.45*lace*smoothstep(-.34,.52,tear))*(.24+.76*crest);
        spray = max(spray,.7896*white*bank*set);
        face += .11*exp2(-run*run*1.6)*bank*set;
    }
    vec3 lighting = .62*w.sun+.75*w.ambient;
    vec3 pale = w.foam*(.58*lighting+.17);
    paint.rgb *= 1.+weight*face;
    paint.rgb += weight*max(face,0.)*.24*w.shallow*lighting;
    // Let the last white line dissolve into the blue.
    float a = weight*spray*visibility*(1.-.46*smoothstep(.52,.95,depth));
    paint.rgb = mix(paint.rgb,pale,a);
    paint.a = mix(paint.a,1.,a);
}
#endif

// Measure all four depths from the water plane at their own texel centres.
float bedDepth(WaterPixel v, float px, out float gap, out float steep, out vec2 wave) {
    vec2 invSize = 1./vec2(textureSize(sceneDepth,0));
    vec2 texel = v.texel, st = texel*invSize;
    float surfaceZ = v.z, height = v.toEye.y;
    vec2 perTexel = v.perTexel;
    vec2 dz = perTexel*v.dz;
    vec2 f;
    vec4 z = gatherBed(texel,invSize,f);
    vec4 waterZ = surfaceZ - dot(f, dz) + vec4(0., dz.x, dz.y, dz.x + dz.y);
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
    vec2 a = v.dx*perTexel.x, b = v.dy*perTexel.y;
    gap = shoreGap(max(depth, 0.), a, b, delta, steep);
    wave = vec2(1e6,0.);
    if (silhouette) gap = 1e6;
    if (max(best.y, other.y) < .001) {
        gap = 1e6;
        return 0.;
    }
    // A ripple a metre from land magnifies any error in the short slope.
    // Measure a wider stretch of sand and reject steps and silhouettes.
    if (LAYER(2) && !silhouette && frame.ambient.w > 0. && px < .075 &&
        depth > .001 && depth < frame.sun.w*.26) {
        vec2 span = clamp(.32 / max(vec2(length(a),length(b)),vec2(.001)), 2.,64.);
        vec4 bankZ = vec4(bankSample(texel-vec2(span.x,0.),invSize),
                          bankSample(texel+vec2(span.x,0.),invSize),
                          bankSample(texel-vec2(0.,span.y),invSize),
                          bankSample(texel+vec2(0.,span.y),invSize));
        vec2 shift = dz*span;
        vec4 plane = surfaceZ + vec4(-shift.x,shift.x,-shift.y,shift.y);
        vec4 bank = (plane-bankZ)*height / max(bankZ+camera[10].z,vec4(1e-8));
        vec2 gradient = (bank.yw-bank.xz)/(2.*span);
        // Opposite samples cancel the slope on a flat beach. Only trust
        // that estimate when the centre and both pairs describe one bank.
        float mean = dot(bank,vec4(.25));
        float sand = mix(depth,mean,.55);
        float cliff;
        float wideGap = shoreGap(max(sand,0.),a,b,gradient,cliff);
        vec2 error = abs(.5*(bank.xz+bank.yw)-depth);
        wave.x = wideGap;
        wave.y = (1.-cliff)*(1.-smoothstep(.025,.095,max(error.x,error.y)));
        // The short slope can read a one-pixel height change as a cliff.
        float noisy = wave.y*smoothstep(.004,.015,abs(depth-mean)+.02*steep);
        gap = mix(gap,wideGap,noisy);
        steep = mix(steep,cliff,wave.y);
#ifdef HAS_OCEAN
        // Dividing by a varying sand slope can turn a long crest into
        // a closed loop over a shallow hollow. Use one beach grade for
        // the moving lines. Keep the measured distance for contacts.
        vec2 wind;
        float coast = seaWeight(wind);
        if (coast > 0.) {
            float det = a.x*b.y - a.y*b.x;
            vec2 change = vec2(gradient.x*b.y-gradient.y*a.y,
                               gradient.y*a.x-gradient.x*b.x);
            float rise = -dot(change,wind)*sign(det)/max(abs(det),1e-8);
            wave.x = mix(wave.x,max(sand,0.)/.16,coast);
            wave.y *= mix(1.,smoothstep(.016,.069,rise),coast);
        }
#endif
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
    if (!LAYER(7) || depth <= 0. || depth >= 2.1 || toEye.y <= .001 || px >= .16 || frame.look.w <= 0.) return vec3(0.);
    float fade = smoothstep(0., .09, depth) * (1. - smoothstep(.35, 2.1, depth));
    fade *= (1. - smoothstep(.04, .16, px)) * smoothstep(0., .45, w.sunDir.y);
    if (fade <= 0.) return vec3(0.);
    vec3 bed = camera[19].xyz - toEye * (1. + depth / toEye.y);
    float pattern = bedLight(bed.xz + depth*w.sunDir.xz, t, frame.look2.y);
    if (pattern <= 0.) return vec3(0.);
    return w.sun * (frame.look.w * pattern * fade * sunAtBed(bed, w.sunDir));
}

float bodyGap(vec2 p, vec2 drift, out float wake, out float arc, out float signedGap) {
    float gap = 1e6;
    wake = 1e6;
    arc = 0.;
    signedGap = 1e6;
    if (frame.time.w > 0.) {
        for (int i = 0; i < frame.body.length(); ++i) {
            vec4 b = frame.body[i];
            if (b.z <= 0.) break; // Contacts are packed nearest first.
            if (abs(world.y - b.w) < .5) {
                vec2 r = p-b.xy;
                float radius = length(r);
                signedGap = min(signedGap, radius - b.z);
                if (abs(radius-b.z) < gap) {
                    gap = abs(radius-b.z);
                    arc = smoothstep(-.1,.55,dot(r,drift)/max(radius,.001)) * step(b.z,radius);
                }
                float along = clamp(dot(r,drift), 0., .52);
                wake = min(wake, abs(length(r-drift*along)-b.z) + .39*along);
            }
        }
    }
    return gap;
}

void main() {
    int debug = int(frame.look2.z);
    vec3 ndc = clip.xyz / clip.w;
    vec2 screen = ndc.xy * vec2(.5, -.5) + .5;
    WaterPixel v = waterPixel(screen,ndc.z);
    vec3 toEye = v.toEye;
    vec2 p = camera[19].xz-toEye.xz;
    vec3 eye = normalize(toEye);
    float px = max(.0001, .5 * length(abs(v.dx)+abs(v.dy)));
    float gap, steep;
    vec2 wave;
    float depth = bedDepth(v, px, gap, steep, wave);
    Water w = waterLight();
    w.flow = current();
    bool pebblesOn = false;
#if !defined(WATER_FAST) && !defined(WATER_NO_PEBBLES)
    pebblesOn = LAYER(1) && LAYER(7) && !LAYER(0);
#endif
    float contact = 1e6, wake = 1e6, body = 1e6, signedBody = 1e6, arc = 0.;
    if (LAYER(2) || debug == 4 || pebblesOn) {
        vec2 drift = dot(w.flow,w.flow) > .0001 ? normalize(w.flow) : vec2(.8,-.6);
        body = bodyGap(p, drift, wake, arc, signedBody);
        // A visible steep contact can still be a rock or an untracked leg.
        contact = min(body, gap + (1.-steep) * 2. * frame.foam.w);
    }
    float t = 4096. - abs(4096. - frame.time.x);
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
    bool hasNormal = (LAYER(5) && eye.y < .62) || debug == 5 || debug == 6;
    if (hasNormal) {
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
    float outer = 0., bedVisible = 1.;
    if (LAYER(2) && frame.sun.w > 0. && frame.ambient.w > 0.) {
        // Keep the same clear buffer between the foam and the lit bed,
        // including the gaps between the incoming lines.
        float reach = min(depth/.23, min(wake,contact)*2.5) / frame.sun.w;
        if (gap >= 1e6 && wake >= 1e6) reach = 2.;
        if (reach < 1.12) {
            if (body < .32) wave = vec2(body,1.);
            else if (steep > .5) {
                wave = vec2(gap,.72*smoothstep(.5,1.,steep));
                arc = 1.;
            } else {
                wave.y *= 1.-smoothstep(0.,.5,steep);
                arc = -1.;
            }
            if (wave.y > 0. && px < .10) {
                outer = outerFoam(p,t,px,wave.x,arc)*wave.y;
                outer *= smoothstep(.004,.023,depth)*(1.-smoothstep(.85,1.12,reach));
            }
        }
        bedVisible = smoothstep(1.12,1.48,reach);
    }
    if (LAYER(2)) bedVisible *= smoothstep(1.5,2.2,min(gap,contact)/w.foamWidth);
    vec4 painted = paintWater(w, p, eye, pigment, gap, contact, ring, mirrored, t, px, shoreFade, outer);
#ifdef HAS_OCEAN
    if (LAYER(2)) seaPaint(painted,w,p,px,depth,contact,breakerVisibility(eye.y,depth,pigment));
#endif
    // Ease open water back into the material's far tint before the vista.
    float farSea = smoothstep(120., 450., length(toEye.xz)) * .25;
    vec3 sea = surface[44].rgb * surface[7].rgb * (.62*w.sun + .75*w.ambient);
    painted.rgb = mix(painted.rgb, sea, farSea);
    float fog = sceneFog(toEye);
    painted.rgb = mix(painted.rgb, light[63].rgb, fog);
    vec3 glow = vec3(0.);
    float glowMask = (1.-fog)*bedVisible*(1. - smoothstep(.25, .75, pigment-depth));
#ifdef SCENE
    vec3 scene = textureLod(sceneColor, sampleUV(screen, SCENE), 0.).rgb;
    bool handledCaustic = false;
#if !defined(WATER_FAST) && !defined(WATER_NO_PEBBLES)
    float pWeight = pebblesOn ? pebbleWeight(depth, pigment, steep, gap, signedBody, px, eye.y, fog, painted.a) : 0.;
    if (pWeight > 0. && toEye.y > .001) {
        if (!hasNormal) {
            n = waterNormal(p, t, ring);
            n = normalize(mix(n, vec3(0., 1., 0.), smoothstep(.12, .5, px)));
        }
        vec3 bed = camera[19].xyz - toEye * (1. + depth / toEye.y);
        vec2 bedXZ = bed.xz + n.xz * (min(depth, .6) * .14);
        float oceanSand = 0.;
#ifdef HAS_OCEAN
        vec2 windDir;
        oceanSand = seaWeight(windDir);
#endif
        PebbleBed pb = riverbedPebbles(bedXZ, int(frame.time.z + .5), px, oceanSand);
        float sunVis = sunAtBed(bed, w.sunDir);
        float ndl = max(dot(pb.normal, w.sunDir), 0.);
        float skyTerm = .72 + .28 * pb.normal.y;
        vec3 stoneLight = (w.sun * (ndl * sunVis * .78) + w.ambient * (skyTerm * .85)) * pb.ao;
        vec3 halfV = normalize(w.sunDir + eye);
        float spec = pow(max(dot(pb.normal, halfV), 0.), 20.) * sunVis * smoothstep(.08, .40, w.sunDir.y);
        vec3 wetSheen = w.sun * (spec * .12 * pb.coverage * pb.ao);
        float sceneLuma = dot(scene, vec3(.299, .587, .114));
        vec3 flatLight = w.sun * (max(w.sunDir.y, 0.) * sunVis * .78) + w.ambient * .85;
        float refLuma = max(dot(flatLight, vec3(.299, .587, .114)) * .22, .015);
        float shadowSync = clamp(sceneLuma / refLuma, .25, 1.35);
        vec3 pebbleRgb = (pb.albedo * stoneLight + wetSheen) * mix(1., shadowSync, .45);
        float bedMix = pWeight * mix(.72, .94, pb.coverage) * mix(1., .55, oceanSand);
        scene = mix(scene, pebbleRgb, bedMix);
        // Sharpened dancing caustics projected across the curved pebble domes (suppressed in shade/night).
        if (frame.look.w > 0.) {
            float sunHeight = smoothstep(.06, .42, w.sunDir.y);
            float sunBright = smoothstep(.04, .22, dot(w.sun, vec3(.33)));
            float foamClear = (1. - .85 * outer);
            if (LAYER(2)) foamClear *= smoothstep(.8, 1.8, min(gap, contact) / w.foamWidth);
            float cDepth = smoothstep(.04, .18, depth) * (1. - smoothstep(.55, 2.15, depth));
            float cPx = 1. - smoothstep(.035, .14, px);
            float cShade = sunVis * sunHeight * sunBright * mix(.35, 1., smoothstep(.02, .10, sceneLuma));
            float cMask = (1. - fog) * cDepth * cPx * cShade * foamClear;
            vec3 pebbleGlow = vec3(0.);
            if (cMask > 0.) {
                vec2 cPos = bed.xz + depth * w.sunDir.xz * .65
                          + pb.normal.xz * .11 + n.xz * (min(depth, .6) * .08);
                float crisp = riverCaustics(cPos, t, frame.look2.y);
                float domeMod = (.45 + .70 * ndl) * (.40 + .60 * pb.ao);
                pebbleGlow = w.sun * (0.85 * frame.look.w * crisp * domeMod * cMask);
            }
            vec3 baseGlow = (pWeight < .999 && glowMask > 0.) ? bedGlow(w, toEye, depth, t, px) * glowMask : vec3(0.);
            glow = mix(baseGlow, pebbleGlow, pWeight);
            handledCaustic = true;
        }
    }
#endif
    if (!handledCaustic && glowMask > 0.) glow = bedGlow(w, toEye, depth, t, px) * glowMask;
    vec3 caustic = glow * (scene*.7 + vec3(.10, .22, .24));
    if (LAYER(1)) {
        vec3 tint = w.shallow*1.5 + .12;
        // The scene is already lit. Limit the extra green on bright sand.
        tint.g = min(tint.g, 1.);
        scene *= mix(vec3(1.), tint, smoothstep(0., .5, depth)*.36);
        scene *= mix(vec3(.97, 1.04, 1.10), vec3(1.), smoothstep(0., .11, depth));
    }
    // Add the lit crest after the bed tint so it stays pale in the shallows.
    scene += .42*vec3(1.12,1.02,.81)*mix(caustic, vec3(dot(caustic, vec3(.299,.587,.114))), .85);
    painted = vec4(mix(scene, painted.rgb, painted.a), 1.);
#else
    if (glowMask > 0.) glow = bedGlow(w, toEye, depth, t, px) * glowMask;
    // Without a scene copy hardware blends the bed later. Compensate for
    // source alpha to add only the transmitted part of the light.
    painted.rgb += glow * (.25 * (1.-painted.a) / max(painted.a, .05));
#endif
#if REMASTER_VARIANT == 308 || REMASTER_VARIANT == 316 || REMASTER_VARIANT == 382
    painted.a *= normal.w;
#endif
    outputWater(painted.rgb, painted.a);
}
