#version 460
#ifndef REMASTER_PASS
#define REMASTER_PASS 0
#endif
#ifndef REMASTER_FLIP_X
#define REMASTER_FLIP_X 0
#endif
#ifndef REMASTER_FLIP_Y
#define REMASTER_FLIP_Y 0
#endif
#ifndef REMASTER_DEPTH_MINUS_ONE
#define REMASTER_DEPTH_MINUS_ONE 0
#endif

layout(std140, set = 0, binding = 24) uniform Vegetation {
    vec4 time, eye, body, sunDir, sun, sky, fog, wind, debug;
    vec4 deep[8], middle[8], bright[8], wood[8], look[32];
} veg;

layout(std140, set = 0, binding = 4) uniform View {
    mat4 viewProjection;
};

// Binding 0: 64-byte FlowerVertex (matches CVM_STRIDE)
layout(location = 0) in vec3 localPos;
layout(location = 1) in vec3 localRoot;
layout(location = 2) in vec4 card;       // uv.x, uv.y, tip (0..1), subPart (0=stem, 1=petal, 2=center)
layout(location = 3) in vec3 outward;
layout(location = 4) in vec3 randomRole; // shade, localSeed, role

// Binding 1: 64-byte FlowerInstance (divisor 1)
layout(location = 5) in vec4 instPosScale;  // world.xyz, scale
layout(location = 6) in vec4 instRotTilt;   // cosYaw, sinYaw, tiltX, tiltZ
layout(location = 7) in vec4 instPetalBase; // linear RGB petal base, color jitter
layout(location = 8) in vec4 instPetalTip;  // linear RGB petal tip, packed (center_id + kind * 4)

layout(location = 0) out vec4 vWorldTip;    // world pos xyz, tip
layout(location = 1) out vec4 vNormalSub;   // world normal xyz, subPart
layout(location = 2) out vec4 vUvShade;     // uv.xy, shade, glint
layout(location = 3) flat out vec4 vPetalBase;
layout(location = 4) flat out vec4 vPetalTip;

invariant gl_Position;
precise gl_Position;

// Foot contact push matching addFeet() in grass_common.glsl (all cm).
void flowerFeet(vec3 pCm, vec4 foot, vec4 trail, inout vec2 push, inout float weight) {
    if (foot.w <= 0.0) return;
    vec3 d = pCm - foot.xyz * 100.0;
    vec3 axis = (trail.xyz - foot.xyz) * 100.0;
    float a2 = dot(axis.xz, axis.xz);
    float t = clamp(dot(d.xz, axis.xz) / (a2 + 100.0), 0.0, 1.0);
    d -= axis * t;
    float r2 = dot(d.xz, d.xz);
    float rad = max(1.0, foot.w * 100.0);
    float f = clamp(1.0 - (r2 * 0.3086 + d.y * d.y * 0.203) / (rad * rad), 0.0, 1.0);
    f *= f * trail.w * mix(1.0, 0.8, t * smoothstep(0.0, 900.0, a2));
    push += d.xz / sqrt(r2 + 36.0) * f;
    weight += f;
}

// Calm wind sway matching grass_common.glsl moveBlade() waves & phase.
// Anchored at stem base (tip == 0); freezes cleanly at t = 0 when CEUS_REMASTER_STILL=1.
vec3 flowerWind(vec3 worldPos, vec3 worldRoot, float tip, float localSeed, out float glint) {
    glint = 0.0;
    if (tip <= 0.0) return vec3(0.0);

    float heading = radians(veg.look[0].x);
    float power = clamp(veg.look[0].y, 0.0, 2.0);
    float gustSize = max(100.0, veg.look[0].z);
    float phase = veg.look[0].w;
    float t = veg.time.x;

    vec2 flow = vec2(cos(heading), sin(heading));
    vec2 side = vec2(-flow.y, flow.x);

    // Exact 4-wave gust field from grass_common.glsl (cm coordinates).
    vec2 cm = worldRoot.xz * 100.0;
    float k = 6.2831853 / gustSize;
    float gx = k * dot(cm, flow) - phase;
    float gy = k * dot(cm, side);
    float warp   = sin(0.73 * gx + 1.83 * gy);
    float swell  = sin(1.41 * gx - 0.91 * gy + 1.3 * warp);
    float blot   = sin(3.17 * gx + 2.31 * gy + 1.6 * swell);
    float fringe = sin(6.83 * gx - 4.73 * gy + 2.1 * blot);
    float gust   = clamp(0.5 + 0.13 * warp + 0.24 * swell + 0.18 * blot + 0.10 * fringe, 0.0, 1.0);

    float here = dot(cm, vec2(0.032, 0.047)) + localSeed * 6.2831853;
    float ripple = sin(here * 0.25 + gx * 5.27 + gy * 3.1 + blot);
    float flick = (t > 0.0)
        // (6.2 and 11.4 rad/s as whole turns per 8192 s, where the clock starts over)
        ? (sin(t * (8084.0 * 6.2831853 / 8192.0) + here + fringe) + 0.35 * sin(t * (14864.0 * 6.2831853 / 8192.0) - here * 1.5 + blot))
        : 0.0;
    float surge = smoothstep(0.15, 0.85, gust + 0.10 * ripple);

    // Calm sway amplitude in cm (gentler than tall grass so blossoms stay readable).
    float bend = 3.2 + 5.8 * surge + tip * tip * flick * (0.45 + 0.45 * gust);
    vec2 drift = power * (flow * max(0.0, bend) + side * 2.1 * (0.65 * ripple + 0.20 * flick * tip));

    vec2 push = vec2(0.0);
    float weight = 0.0;
    flowerFeet(worldPos * 100.0, veg.look[1], veg.look[2], push, weight);
    float flatten = clamp(weight, 0.0, 1.0);

    vec2 lean = drift * (1.0 - flatten) + push * 22.0 / max(1.0, weight);
    float drop = -0.012 * dot(lean, lean) - flatten * 10.0;
    float curve = tip * (0.35 + 0.65 * tip);

    glint = clamp((2.0 * surge - 1.0) * 0.55 + 0.35 * ripple, -1.0, 1.0) * tip * min(power, 1.0) * (1.0 - flatten);
    return vec3(lean.x, drop, lean.y) * (curve * 0.01);
}

void main() {
    vec3 origin = instPosScale.xyz;
    float scale = instPosScale.w;
    float cy = instRotTilt.x, sy = instRotTilt.y;
    float tx = instRotTilt.z, tz = instRotTilt.w;

    // Distance fade: smoothly tuck distant flowers into the ground without popping.
    float camDist = distance(origin, veg.eye.xyz);
    float fade = smoothstep(26.0, 38.0, camDist);
    if (fade >= 0.995) {
        gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
        return;
    }

    // Rotate around Y, then apply subtle organic cluster tilt.
    vec3 p = localPos * scale;
    vec3 r = localRoot * scale;
    vec3 rp = vec3(cy * p.x - sy * p.z, p.y, sy * p.x + cy * p.z);
    vec3 rr = vec3(cy * r.x - sy * r.z, r.y, sy * r.x + cy * r.z);

    // Organic lean proportional to height above stem base.
    rp.x += rp.y * tx;
    rp.z += rp.y * tz;

    vec3 worldRoot = origin + rr;
    vec3 worldPos = origin + rp;

    float tip = card.z;
    float glint = 0.0;
    worldPos += flowerWind(worldPos, worldRoot, tip, randomRole.y, glint);

    // Shrink gently into the ground at far fade distance.
    worldPos.y -= max(0.0, rp.y) * fade;

    // Transform normal by yaw + subtle tilt.
    vec3 n = vec3(cy * outward.x - sy * outward.z, outward.y, sy * outward.x + cy * outward.z);
    n = normalize(n + vec3(tx, 0.0, tz) * 0.35);

    gl_Position = viewProjection * vec4(worldPos, 1.0);
#if REMASTER_FLIP_X
    gl_Position.x = -gl_Position.x;
#endif
#if REMASTER_FLIP_Y
    gl_Position.y = -gl_Position.y;
#endif
#if REMASTER_DEPTH_MINUS_ONE
    gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;
#endif

    vWorldTip = vec4(worldPos, tip);
    vNormalSub = vec4(n, card.w);
    vUvShade = vec4(card.xy, randomRole.x, glint);
    vPetalBase = instPetalBase;
    vPetalTip = instPetalTip;
}
