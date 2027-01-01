// Shared sampling, triplanar, anti-repetition, and octahedral normal helpers
// for stylized ground and rock surface replacements.

#if REMASTER_GROUND
layout(set = 1, binding = 28) uniform sampler2DArray groundAlbedo;
layout(set = 1, binding = 29) uniform sampler2DArray groundNormal;
layout(set = 1, binding = 30) uniform sampler2DArray groundRough;

struct GroundSample {
    vec3 albedo;
    vec3 normal;   // world-space unit normal
    float rough;
    float height;
};

// Matches the deferred G-buffer 12-bit octahedral normal packing in c2.rgb.
vec3 groundDecodeOct(vec3 enc) {
    vec3 b = floor(enc * 255.0 + 0.5);
    float ox12 = b.r * 16.0 + floor(b.g / 16.0);
    float oy12 = mod(b.g, 16.0) * 256.0 + b.b;
    vec2 o = clamp((vec2(ox12, oy12) - 2047.0) / 2047.0, -1.0, 1.0);
    vec3 n = vec3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        vec2 s = vec2(o.x < 0.0 ? -1.0 : 1.0, o.y < 0.0 ? -1.0 : 1.0);
        n.xy = (1.0 - abs(o.yx)) * s;
    }
    return normalize(n);
}

vec3 groundEncodeOct(vec3 n) {
    n = normalize(n);
    float denom = abs(n.x) + abs(n.y) + abs(n.z);
    vec2 o = n.xy / max(denom, 1e-6);
    if (n.z <= 0.0) {
        vec2 s = vec2(o.x < 0.0 ? -1.0 : 1.0, o.y < 0.0 ? -1.0 : 1.0);
        o = (1.0 - abs(o.yx)) * s;
    }
    vec2 q = roundEven(clamp(o, -1.0, 1.0) * 2047.0 + 2047.0);
    float r = floor(q.x / 16.0);
    float g = floor(fract(q.x / 16.0) * 256.0 + floor(q.y / 256.0));
    float b = floor(q.y - floor(q.y / 256.0) * 256.0);
    return vec3(r, g, b) / 255.0;
}

// Slow low-frequency brightness patches (8-15 m wavelength, ~+-8%) to break
// large-scale repetition on cliffs and hills without visible tiling.
float groundMacroTone(vec2 p) {
    float a = sin(p.x * 0.55 + p.y * 0.37) * cos(p.x * 0.31 - p.y * 0.49);
    float b = sin(p.x * 0.41 - p.y * 0.43 + 1.3);
    return 1.0 + 0.055 * a + 0.035 * b;
}

// Dual-scale anti-repetition fetch with explicit derivatives (safe inside branches).
// Fades smoothly from near tile to a 3.0x larger, 40-degree rotated sample
// between 15 m and 40 m.
void groundFetch2D(vec2 p, vec2 dpx, vec2 dpy, float tileM, float layer, float dist,
                   out vec4 albH, out vec3 tn, out float rough) {
    float farT = smoothstep(15.0, 40.0, dist);
    float nrmStrength = 1.0 - 0.40 * smoothstep(45.0, 115.0, dist);
    float invTile = 1.0 / tileM;
    vec4 ah0 = vec4(0.0);
    vec2 nxy0 = vec2(0.0);
    float r0 = 0.9;
    if (farT < 0.999) {
        vec2 uv0 = p * invTile;
        vec2 dx0 = dpx * invTile;
        vec2 dy0 = dpy * invTile;
        ah0 = textureGrad(groundAlbedo, vec3(uv0, layer), dx0, dy0);
        nxy0 = textureGrad(groundNormal, vec3(uv0, layer), dx0, dy0).rg * 2.0 - 1.0;
        r0 = textureGrad(groundRough, vec3(uv0, layer), dx0, dy0).r;
    }
    if (farT > 0.001) {
        // 40-degree rotation (cos 40 = 0.766044, sin 40 = 0.642788)
        const mat2 rot = mat2(0.766044, -0.642788, 0.642788, 0.766044);
        const mat2 invRot = mat2(0.766044, 0.642788, -0.642788, 0.766044);
        float invFar = invTile / 3.0;
        vec2 uv1 = (rot * p) * invFar + vec2(0.37, 0.61);
        vec2 dx1 = (rot * dpx) * invFar;
        vec2 dy1 = (rot * dpy) * invFar;
        vec4 ah1 = textureGrad(groundAlbedo, vec3(uv1, layer), dx1, dy1);
        vec2 nxy1 = invRot * (textureGrad(groundNormal, vec3(uv1, layer), dx1, dy1).rg * 2.0 - 1.0);
        float r1 = textureGrad(groundRough, vec3(uv1, layer), dx1, dy1).r;
        if (farT >= 0.999) {
            ah0 = ah1;
            nxy0 = nxy1;
            r0 = r1;
        } else {
            ah0 = mix(ah0, ah1, farT);
            nxy0 = mix(nxy0, nxy1, farT);
            r0 = mix(r0, r1, farT);
        }
    }
    nxy0 *= nrmStrength;
    float nz = sqrt(max(1.0 - dot(nxy0, nxy0), 0.04));
    albH = ah0;
    tn = vec3(nxy0, nz);
    rough = r0;
}

// Planar XZ sample mapped onto terrain surface normal baseN.
// Matches OpenGL (+X right, +Y up) tangent normals with UV = (+X, +Z).
GroundSample groundSamplePlanar(vec3 worldPos, vec3 dpdx, vec3 dpdy, vec3 baseN,
                                float tileM, float layer, float dist) {
    vec4 ah;
    vec3 tn;
    float rough;
    groundFetch2D(worldPos.xz, dpdx.xz, dpdy.xz, tileM, layer, dist, ah, tn, rough);
    float invXY = inversesqrt(max(baseN.x * baseN.x + baseN.y * baseN.y, 1e-6));
    vec3 T = vec3(baseN.y * invXY, -baseN.x * invXY, 0.0);
    vec3 B = normalize(cross(T, baseN));
    vec3 wN = normalize(T * tn.x + B * tn.y + baseN * tn.z);
    GroundSample s;
    s.albedo = ah.rgb * groundMacroTone(worldPos.xz);
    s.normal = wN;
    s.rough = rough;
    s.height = ah.a;
    return s;
}

// World-space triplanar sample (cliffs and loose rocks).
// Uses a sharp height-modulated seam (~10% mixed band) so one projection side
// clearly wins and orthogonal cracks do not ghost across each other.
GroundSample groundSampleTriplanar(vec3 worldPos, vec3 dpdx, vec3 dpdy, vec3 baseN,
                                   float tileM, float layer, float dist) {
    vec3 an = abs(baseN);
    float m = max(an.x, max(an.y, an.z));
    const float band = 0.14;
    vec3 sw = clamp((an - (m - band)) / band, 0.0, 1.0);

    vec3 albX = vec3(0.0), nX = vec3(0.0); float rX = 0.0, hX = 0.0, wX = 0.0;
    vec3 albY = vec3(0.0), nY = vec3(0.0); float rY = 0.0, hY = 0.0, wY = 0.0;
    vec3 albZ = vec3(0.0), nZ = vec3(0.0); float rZ = 0.0, hZ = 0.0, wZ = 0.0;

    if (sw.x > 0.001) {
        vec4 ah; vec3 tn; float r;
        groundFetch2D(vec2(worldPos.z, -worldPos.y), vec2(dpdx.z, -dpdx.y), vec2(dpdy.z, -dpdy.y),
                      tileM, layer, dist, ah, tn, r);
        albX = ah.rgb;
        nX = normalize(vec3(abs(baseN.x) * tn.z * (baseN.x < 0.0 ? -1.0 : 1.0), baseN.y + tn.y, baseN.z + tn.x));
        rX = r; hX = ah.a;
        float seam = 1.0 - abs(2.0 * sw.x - 1.0);
        wX = pow(max(sw.x + (hX - 0.5) * 0.35 * seam, 0.0), 4.0);
    }
    if (sw.y > 0.001) {
        vec4 ah; vec3 tn; float r;
        groundFetch2D(worldPos.xz, dpdx.xz, dpdy.xz, tileM, layer, dist, ah, tn, r);
        albY = ah.rgb;
        nY = normalize(vec3(baseN.x + tn.x, abs(baseN.y) * tn.z * (baseN.y < 0.0 ? -1.0 : 1.0), baseN.z - tn.y));
        rY = r; hY = ah.a;
        float seam = 1.0 - abs(2.0 * sw.y - 1.0);
        wY = pow(max(sw.y + (hY - 0.5) * 0.35 * seam, 0.0), 4.0);
    }
    if (sw.z > 0.001) {
        vec4 ah; vec3 tn; float r;
        groundFetch2D(vec2(worldPos.x, -worldPos.y), vec2(dpdx.x, -dpdx.y), vec2(dpdy.x, -dpdy.y),
                      tileM, layer, dist, ah, tn, r);
        albZ = ah.rgb;
        nZ = normalize(vec3(baseN.x + tn.x, baseN.y + tn.y, abs(baseN.z) * tn.z * (baseN.z < 0.0 ? -1.0 : 1.0)));
        rZ = r; hZ = ah.a;
        float seam = 1.0 - abs(2.0 * sw.z - 1.0);
        wZ = pow(max(sw.z + (hZ - 0.5) * 0.35 * seam, 0.0), 4.0);
    }

    float wSum = wX + wY + wZ;
    float invW = 1.0 / max(wSum, 1e-5);
    wX *= invW; wY *= invW; wZ *= invW;

    vec3 alb = albX * wX + albY * wY + albZ * wZ;
    vec3 wN = nX * wX + nY * wY + nZ * wZ;
    float rough = rX * wX + rY * wY + rZ * wZ;
    float height = hX * wX + hY * wY + hZ * wZ;

    GroundSample s;
    float occ = mix(0.84, 1.03, smoothstep(0.08, 0.52, height));
    s.albedo = alb * occ * groundMacroTone(worldPos.xz + worldPos.yy * 0.5);
    s.normal = normalize(wN);
    s.rough = rough;
    s.height = height;
    return s;
}
#endif
