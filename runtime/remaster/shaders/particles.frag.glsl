#version 450
#extension GL_GOOGLE_include_directive : enable

layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 state;   // world_pos.xyz, alpha
layout(location = 2) in float light;
layout(location = 3) flat in vec4 pigment; // rgb, w shape_id
layout(location = 4) in vec4 extra;   // x airborne/sun, y depth_fade_m, z emissive, w seed

layout(location = 0) out vec4 colour;

layout(std140, binding = 0) uniform Frame {
    mat4 VP;
    vec4 eyeTime, wind, options, env, depthParams;
    vec4 crown[64], base[64];
    vec4 key, sun, sky, fog, limits, grid, ambient, counts;
};

layout(binding = 2) uniform sampler2D leafT;
layout(binding = 4) uniform sampler2D depthT;

#include "falling_ink.glsl"

// Procedural painted shapes (all original, zero game textures)
vec4 shapeMask(int shape, vec2 p, float var) {
    float r = length(p);
    if (shape <= 6) {
        if (shape == 5) return vec4(0.82, 0.91, 1.0, 1.0 - smoothstep(0.25, 1.0, r));
        return leafInk(p, float(shape));
    }
    if (shape == 10) {
        // Firefly: tiny bright warm core with soft, weak halo fading smoothly to zero (no rim)
        float core = exp(-r * r * 18.0);
        float halo = 0.24 * exp(-r * r * 3.2) * (1.0 - smoothstep(0.55, 0.98, r));
        float a = clamp(core + halo, 0.0, 1.0);
        vec3 col = mix(vec3(0.80, 0.96, 0.35), vec3(1.0, 0.99, 0.88), core);
        return vec4(col, a);
    }
    if (shape == 11) {
        // Dandelion seed: readable stalk + sunlit feathery umbrella tuft near (var=0), soft warm-white dot far (var=1)
        float inStalk = step(-0.78, p.y) * step(p.y, 0.25);
        float stalk = inStalk * (1.0 - smoothstep(0.04, 0.11, abs(p.x)));
        float achene = 1.0 - smoothstep(0.07, 0.18, length(p - vec2(0.0, -0.70)));
        vec2 tq = p - vec2(0.0, 0.26);
        float tr = length(tq * vec2(0.88, 1.18));
        float tang = atan(tq.y, tq.x);
        float rays = 0.72 + 0.28 * sin(tang * 9.0);
        float tuft = (1.0 - smoothstep(0.22, 0.76, tr)) * smoothstep(-0.38, 0.08, tq.y) * rays;
        float tuftCore = 1.0 - smoothstep(0.0, 0.28, tr);
        float nearAlpha = clamp(tuft * 0.95 + tuftCore * 0.85 + stalk * 0.72 + achene * 0.85, 0.0, 1.0);
        vec3 nearCol = mix(vec3(1.0, 0.98, 0.92), vec3(0.72, 0.62, 0.46), clamp(achene * 0.8 + stalk * 0.35, 0.0, 1.0));
        float farAlpha = (1.0 - smoothstep(0.15, 0.80, r));
        float a = mix(nearAlpha, farAlpha * 0.92, var);
        vec3 col = mix(nearCol, vec3(0.99, 0.97, 0.91), var);
        return vec4(col, a);
    }
    if (shape == 12) {
        // Tiny sunlit speck under trees: ultra-soft round mote
        float a = (1.0 - smoothstep(0.0, 1.0, r));
        return vec4(1.0, 1.0, 1.0, a * a);
    }
    if (shape == 13) {
        // Crisp painted water landing ring
        float ang = atan(p.y, p.x);
        float ringR = 0.76;
        float w = mix(0.20, 0.09, var);
        float wobble = 0.012 * sin(ang * 5.0 + var * 6.0);
        float d = abs(r - ringR + wobble);
        float breakUp = 0.84 + 0.16 * sin(ang * 6.0 + var * 8.0);
        float a = (1.0 - smoothstep(w * 0.45, w, d)) * breakUp;
        return vec4(0.96, 1.0, 1.0, a);
    }
    if (shape == 14) {
        // Water splash particle: var < 0.5 => small irregular painted speck (1-2 cm);
        // var >= 0.5 => crisp painted teardrop (pale nearly-white, faint blue-green hint only in largest centers)
        if (var < 0.5) {
            float ang = atan(p.y, p.x);
            float jag = 0.16 * sin(ang * 3.0 + var * 25.0) + 0.10 * cos(ang * 5.0 - var * 17.0);
            float d = length(vec2(p.x * 1.15, p.y * 0.92)) + jag;
            float mask = 1.0 - smoothstep(0.58, 0.72, d);
            if (mask <= 0.001) return vec4(0.0);
            return vec4(vec3(0.95, 0.98, 0.99), mask * 0.88);
        }
        float t = clamp((p.y + 0.92) / 1.78, 0.0, 1.0); // 0=tail tip, 1=rounded head
        float profile = pow(t, 0.62) * sqrt(max(0.0, 1.0 - max(0.0, (t - 0.66) / 0.34) * max(0.0, (t - 0.66) / 0.34))) * 0.84;
        float outside = (p.y < -0.92 || p.y > 0.86) ? 1.0 : (abs(p.x) - profile);
        float mask = 1.0 - smoothstep(-0.04, 0.05, outside);
        if (mask <= 0.001) return vec4(0.0);
        float rimBand = 1.0 - smoothstep(0.08, 0.32, -outside);
        // Pale, low saturation: only the largest drops (var near 1.0) have a faint blue-green tint in the middle
        float tintAmt = smoothstep(0.70, 1.0, var);
        vec3 midCol = mix(vec3(0.92, 0.96, 0.97), vec3(0.82, 0.91, 0.93), tintAmt);
        vec3 rimCol = vec3(0.98, 0.99, 1.0);
        vec3 col = mix(midCol, rimCol, rimBand);
        float a = mask * mix(0.66, 0.96, rimBand);
        return vec4(col, a);
    }
    if (shape == 15) {
        // Tapered grass bladelet
        float width = max(0.0, 1.0 - p.x * p.x);
        float a = 1.0 - smoothstep(width * 0.7, width, abs(p.y - 0.15 * p.x * p.x));
        return vec4(vec3(0.88 + 0.22 * (0.5 + 0.5 * p.x)), a);
    }
    if (shape == 16) {
        // Soft dust / sand / snow dab
        float n = 0.14 * sin(atan(p.y, p.x) * 3.0 + var * 6.283);
        float a = 1.0 - smoothstep(0.25, 0.95, r + n);
        return vec4(1.0, 1.0, 1.0, a);
    }
    if (shape == 17) {
        // Painted soft mist wisp: two overlapping soft clouds
        float a1 = 1.0 - smoothstep(0.0, 0.95, length(p - vec2(-0.18, 0.05)));
        float a2 = 1.0 - smoothstep(0.0, 0.85, length(p - vec2(0.22, -0.06)));
        float a = clamp(a1 * a1 * 0.75 + a2 * a2 * 0.65, 0.0, 1.0);
        return vec4(1.0, 1.0, 1.0, a);
    }
    if (shape == 18) {
        // Mud bubble: dark sheen rim
        float rim = 1.0 - smoothstep(0.06, 0.24, abs(r - 0.72));
        float fill = (1.0 - smoothstep(0.0, 0.75, r)) * 0.25;
        float hi = (1.0 - smoothstep(0.0, 0.28, length(p - vec2(-0.22, 0.22)))) * 0.55;
        return vec4(vec3(0.75 + hi), clamp(rim * 0.85 + fill, 0.0, 1.0));
    }
    if (shape == 19) {
        // Subtle diamond-dust ice glint (soft lozenge, not a sharp star)
        float d = (abs(p.x) + abs(p.y)) * 0.78 + r * 0.22;
        float a = pow(1.0 - smoothstep(0.0, 0.95, d), 1.8);
        return vec4(1.0, 1.0, 1.0, a);
    }
    if (shape == 21) {
        // Wind-slanted storm precipitation streak: var 0 = crisp rain streak, var 1 = softer sleet/snow streak
        float along = 1.0 - smoothstep(0.10, 1.0, abs(p.y));
        float taper = mix(0.42, 0.95, pow(along, 0.65));
        float edge = mix(0.55, 0.95, var);
        float across = 1.0 - smoothstep(taper * (1.0 - edge * 0.7), taper, abs(p.x));
        float head = 0.78 + 0.22 * smoothstep(-0.8, 0.6, -p.y);
        float a = across * pow(along, mix(0.75, 1.15, var)) * head;
        return vec4(mix(vec3(0.86, 0.92, 0.98), vec3(0.97, 0.99, 1.0), across * 0.6), a);
    }
    if (shape == 22) {
        // Soft painterly diamond snow crystal (blizzard lozenge flake with feathered 4-point silhouette)
        vec2 q = vec2(p.x * 0.85, p.y * 1.15);
        float diamond = abs(q.x) + abs(q.y);
        float star = pow(abs(q.x), 0.72) + pow(abs(q.y), 0.72);
        float d = mix(diamond, star, 0.45);
        float body = 1.0 - smoothstep(0.18, 0.92, d);
        float core = exp(-r * r * 7.5);
        float a = clamp(body * 0.72 + core * 0.55, 0.0, 1.0);
        vec3 col = mix(vec3(0.84, 0.90, 0.98), vec3(0.98, 0.99, 1.0), core);
        return vec4(col, a);
    }
    // shape == 20: Painted flower petal
    float t = 0.5 + 0.5 * p.x;
    float w = sin(clamp(t, 0.0, 1.0) * 3.14159265) * 0.85;
    float notch = 0.14 * exp(-pow((p.x - 0.75) * 4.0, 2.0)) * (1.0 - smoothstep(0.0, 0.25, abs(p.y)));
    float a = 1.0 - smoothstep(max(0.0, w - 0.15 - notch), max(0.02, w - notch), abs(p.y));
    return vec4(vec3(0.92 + 0.14 * t), a);
}

void main() {
    int shape = int(pigment.w + 0.5);
    vec4 ink = shapeMask(shape, uv, extra.w);
    float alpha = state.w * ink.a;
    if (alpha <= 0.002) discard;

    // Soft geometry intersection fade (when scene depth texture is bound)
    if (depthParams.z > 0.0) {
        vec2 screenUV = gl_FragCoord.xy * depthParams.zw;
        float sceneZ = texture(depthT, screenUV).r;
        float zn = depthParams.x, zf = depthParams.y;
        float linScene = (zn * zf) / max(1e-6, zn + sceneZ * (zf - zn));
        float linPart  = (zn * zf) / max(1e-6, zn + gl_FragCoord.z * (zf - zn));
        float fade = clamp((linScene - linPart) / max(0.05, extra.y), 0.0, 1.0);
        alpha *= fade;
        if (alpha <= 0.002) discard;
    }

    vec3 paint = ink.rgb * (shape == 5 ? vec3(1.0) : pigment.rgb);
    vec3 c;
    if (extra.z > 0.0) {
        // Only fireflies glow
        c = paint * extra.z;
    } else {
        if (shape == 13 || shape == 14) {
            // Scene-lit water spray: takes sky.rgb*sky.w + sun.rgb*sun.w directly so drops turn warm at dusk and dark at night
            vec3 waterLight = sky.rgb * sky.w * vec3(0.48, 0.56, 0.68) + sun.rgb * sun.w * vec3(0.86, 0.78, 0.64);
            c = paint * waterLight;
            vec3 over = max(c - 0.82, vec3(0.0));
            c = c - over + over / (1.0 + 3.0 * over);
        } else if (shape == 21 || shape == 22) {
            // Scene-lit storm precipitation: catches overcast sky scatter & sun sheen, naturally darkens at night
            vec3 stormLight = sky.rgb * sky.w * vec3(0.68, 0.76, 0.88) + sun.rgb * sun.w * vec3(0.75, 0.70, 0.62);
            float overcastFloor = (1.0 - key.w) * 0.22;
            c = paint * (stormLight + vec3(0.72, 0.80, 0.92) * overcastFloor);
            vec3 over = max(c - 0.84, vec3(0.0));
            c = c - over + over / (1.0 + 3.0 * over);
        } else {
            // Exact scene lighting model from falling.frag.glsl
            vec3 skyLight = sky.rgb * sky.w * vec3(0.38, 0.51, 0.81);
            vec3 direct = sun.rgb * sun.w * vec3(0.71, 0.50, 0.12);
            // Sunlit seeds (11), specks (12), and ice glints (19) catch direct sun strongly so they read brighter than grass
            float sunMix = (shape == 11 || shape == 12 || shape == 19) ? 1.15 : mix(0.24, 0.87, extra.x);
            vec3 amb = (shape == 12 || shape == 19) ? skyLight * 0.20 : skyLight;
            c = paint * light * (amb + direct * sunMix);
            if (shape == 11) {
                // Warm backlit rim on dandelion fluff in daylight (scales strictly with sun.w -> zero in shade/night)
                c += paint * sun.rgb * sun.w * vec3(0.28, 0.24, 0.14);
            }
            if (shape <= 6) {
                c += dot(paint, vec3(0.30, 0.60, 0.10)) * sky.w * mix(vec3(0.11, 0.19, 0.42), vec3(0.06, 0.17, 0.34), key.w);
            }
            vec3 over = max(c - 0.73, vec3(0.0));
            c = c - over + over / (1.0 + 3.7 * over);
        }
    }

    // Distance & height fog matching scene
    vec3 ray = state.xyz - eyeTime.xyz;
    vec2 f = clamp((vec2(length(ray), abs(ray.y)) - limits.xz) / max(vec2(0.0001), limits.yw - limits.xz), 0.0, 1.0);
    colour = vec4(mix(c, fog.rgb, min(1.0, f.x + f.y) * fog.w), alpha);
}
