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
    // (the relief is pebbles and ripples a few mm high, yet their sides lean up to 79 degrees in the normal map: turned
    // from the sun they were black specks. Gentle slopes stay as they are, steep ones level off at ~33 degrees)
    float tilt = length(tn.xy);
    if (tilt > 1e-4) {
        tn.xy *= 0.55 * tanh(tilt / 0.55) / tilt;
        tn.z = sqrt(1.0 - dot(tn.xy, tn.xy));
    }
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

// ============================================================================
// Sculpted Painterly Cliffs, Faceted Stone Relief & Lichen/Snow Ledges (PR #6)
// Pure world-space procedural ALU (0 extra texture VRAM, analytical distance
// attenuation for zero shimmer across 0-250 m).
// ============================================================================

// Encoding on grass.variation.w:
//   <= 0.5 : remaster_ground disabled
//   ~0.75  : remaster_ground enabled, CEUS_CLIFF_SCULPT=0
//   >= 0.9 : remaster_ground enabled, CEUS_CLIFF_SCULPT=1 (default)
bool groundCliffSculptEnabled(float groundFlag) {
    return groundFlag > 0.9;
}

vec3 cliffHash33(vec3 p) {
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.xxy + p.yxx) * p.zyx);
}

float cliffValueNoise3(vec3 p) {
    vec3 i = floor(p);
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);

    float n000 = cliffHash33(i + vec3(0.0, 0.0, 0.0)).x;
    float n100 = cliffHash33(i + vec3(1.0, 0.0, 0.0)).x;
    float n010 = cliffHash33(i + vec3(0.0, 1.0, 0.0)).x;
    float n110 = cliffHash33(i + vec3(1.0, 1.0, 0.0)).x;
    float n001 = cliffHash33(i + vec3(0.0, 0.0, 1.0)).x;
    float n101 = cliffHash33(i + vec3(1.0, 0.0, 1.0)).x;
    float n011 = cliffHash33(i + vec3(0.0, 1.0, 1.0)).x;
    float n111 = cliffHash33(i + vec3(1.0, 1.0, 1.0)).x;

    float nx00 = mix(n000, n100, f.x);
    float nx10 = mix(n010, n110, f.x);
    float nx01 = mix(n001, n101, f.x);
    float nx11 = mix(n011, n111, f.x);
    return mix(mix(nx00, nx10, f.y), mix(nx01, nx11, f.y), f.z);
}

struct CliffFacet {
    vec3 planeN;     // stable unit tilt vector shared across one chiseled facet
    vec3 bevelN;     // unit normal pointing across the nearest Voronoi fissure
    float edgeDist;  // perpendicular Euclidean distance to the nearest facet crack
    float cellTone;  // stable painterly value step in [0, 1] per stone plane
};

// Seamless 3D Voronoi rock-block decomposition. Inside each cell every pixel
// shares one flat chiseled plane tilt and painterly value; along cell walls
// exact bisector distance drives crevice AO and crisp bevel highlights.
CliffFacet cliffWorleyFacets(vec3 p) {
    vec3 base = floor(p);
    vec3 f = fract(p);

    float d1 = 1e9;
    float d2 = 1e9;
    vec3 bestId = base;
    vec3 bestDiff = vec3(0.0);
    vec3 secondDiff = vec3(1.0, 0.0, 0.0);

    for (int z = -1; z <= 1; ++z) {
        for (int y = -1; y <= 1; ++y) {
            for (int x = -1; x <= 1; ++x) {
                vec3 cellOff = vec3(float(x), float(y), float(z));
                vec3 cid = base + cellOff;
                vec3 jitter = 0.14 + 0.72 * cliffHash33(cid);
                vec3 diff = cellOff + jitter - f;
                float dist2 = dot(diff, diff);
                if (dist2 < d1) {
                    d2 = d1;
                    secondDiff = bestDiff;
                    d1 = dist2;
                    bestDiff = diff;
                    bestId = cid;
                } else if (dist2 < d2) {
                    d2 = dist2;
                    secondDiff = diff;
                }
            }
        }
    }

    vec3 bisector = secondDiff - bestDiff;
    float bLen = max(length(bisector), 1e-4);
    vec3 bevelN = bisector / bLen;
    float edgeDist = max(0.0, dot(0.5 * (bestDiff + secondDiff), bevelN));

    vec3 h = cliffHash33(bestId + vec3(19.3, 7.1, 31.7));
    vec3 rawTilt = h * 2.0 - 1.0;
    vec3 planeN = rawTilt * inversesqrt(max(dot(rawTilt, rawTilt), 1e-5));

    CliffFacet outF;
    outF.planeN = planeN;
    outF.bevelN = bevelN;
    outF.edgeDist = edgeDist;
    outF.cellTone = cliffHash33(bestId + vec3(53.9, 11.3, 5.7)).x;
    return outF;
}

// World-space sculpted relief for steep cliffs (baseN.y < 0.65) and distant
// alpine/mountain faces (40-250 m). Modifies s.albedo, s.normal, s.rough, and
// s.height in place with analytical distance filtering to prevent shimmering.
void sculptCliffFace(vec3 worldPos, vec3 baseN, float dist, int area,
                     float grassEdge, inout GroundSample s) {
    // Active on steep cliff faces up close and on broad distant mountain slopes.
    float wallMask = smoothstep(0.76, 0.36, baseN.y);
    float distantPeak = smoothstep(35.0, 90.0, dist) * smoothstep(0.84, 0.42, baseN.y);
    float sculptMask = max(wallMask, distantPeak * 0.85);
    if (sculptMask <= 0.002) return;

    // Distance attenuation bands:
    //   nearDetail: crisp 3D Worley facets & micro fissures (0..68 m)
    //   midStrata : medium ~2.4 m stepped geological ledges (0..240 m)
    //   macroBand : monumental 11-23 m mountain strata & chutes (40..250 m, shimmer-free)
    float nearDetail = 1.0 - smoothstep(22.0, 68.0, dist);
    float midStrata = 1.0 - smoothstep(95.0, 245.0, dist);
    float macroBand = smoothstep(18.0, 60.0, dist) * (1.0 - 0.30 * smoothstep(190.0, 340.0, dist));

    // Gently dipping, smoothly warped geological bedding height.
    float dip = worldPos.x * 0.042 - worldPos.z * 0.031;
    float macroWarp = (cliffValueNoise3(worldPos * vec3(0.032, 0.022, 0.032)) - 0.5) * 4.4;
    float strataY = worldPos.y + dip + macroWarp;

    // Medium stepped strata shelves (~2.4 m vertical rhythm) + undercut overhang lip.
    float ph = strataY * 0.42;
    float fracPh = fract(ph);
    float shelfLip = smoothstep(0.08, 0.32, fracPh) * (1.0 - smoothstep(0.68, 0.96, fracPh));
    float overhang = smoothstep(0.18, 0.03, fracPh) * smoothstep(0.0, 0.045, fracPh);
    float bandId = floor(ph);
    float bandHash = fract(sin(bandId * 17.31 + 1.9) * 43758.5453);
    float bandTone = mix(0.92, 1.08, bandHash);

    // Smooth macro mountain strata & diagonal alpine rock ribs (40-250 m).
    float macroWave = 0.58 * sin(strataY * 0.27) + 0.42 * sin(strataY * 0.125 + 1.4);
    float ribPhase = dot(worldPos.xz, vec2(0.082, -0.058)) + macroWarp * 0.55;
    float ribWave = sin(ribPhase) * cos(ribPhase * 0.47 + worldPos.y * 0.06);
    float macroShade = 1.0 + (0.11 * macroWave + 0.08 * ribWave) * macroBand * sculptMask;

    // Stepped strata normal tilt (upward catch on shelf tops, downward in overhangs).
    vec3 horizN = vec3(baseN.x, 0.0, baseN.z);
    float hLen = length(horizN);
    vec3 outDir = hLen > 1e-4 ? (horizN / hLen) : vec3(1.0, 0.0, 0.0);
    vec3 tangDir = vec3(-outDir.z, 0.0, outDir.x);

    float strataTiltY = (0.34 * shelfLip - 0.46 * overhang) * midStrata * wallMask
                      + (0.22 * macroWave) * macroBand * sculptMask;
    float ribTiltT = 0.20 * cos(ribPhase) * macroBand * sculptMask;
    vec3 sculptedN = s.normal + vec3(0.0, strataTiltY, 0.0) + tangDir * ribTiltT;

    float crackAO = 1.0;
    float facetTone = 1.0;
    float ridgeMask = 0.0;

    // Near-to-mid angular faceted Worley stone blocks (distance-culled past 68 m).
    if (nearDetail > 0.005) {
        // Horizontally elongated sedimentary/volcanic cliff blocks (~3.6 m wide x 2.2 m tall).
        vec3 blockP = worldPos * vec3(0.28, 0.45, 0.28);
        CliffFacet f = cliffWorleyFacets(blockP);

        // Chiseled flat facet normal aligned with the outward cliff hemisphere.
        vec3 facetDir = f.planeN;
        if (dot(facetDir, baseN) < 0.0) facetDir = -facetDir;
        vec3 flatFace = normalize(mix(baseN, facetDir, 0.42));

        float bevelBand = 1.0 - smoothstep(0.03, 0.16, f.edgeDist);
        vec3 bevelTilt = f.bevelN * (0.28 * bevelBand);
        sculptedN = normalize(mix(sculptedN, flatFace, 0.46 * wallMask * nearDetail)
                              + bevelTilt * (wallMask * nearDetail));

        crackAO = smoothstep(0.015, 0.145, f.edgeDist);
        ridgeMask = smoothstep(0.06, 0.16, f.edgeDist) * (1.0 - smoothstep(0.16, 0.30, f.edgeDist));
        facetTone = mix(0.91, 1.09, f.cellTone);
    }

    s.normal = normalize(sculptedN);

    // Crevice & overhang cavity ambient occlusion + subtle geological value stepping.
    float strataCrevice = 1.0 - 0.42 * overhang * midStrata;
    float fissureOcc = mix(0.48, 1.04, crackAO);
    float cavityAO = mix(1.0, fissureOcc * strataCrevice, sculptMask * (0.40 + 0.60 * nearDetail));
    float toneMod = mix(1.0, facetTone, wallMask * nearDetail)
                  * mix(1.0, bandTone, 0.70 * wallMask * midStrata)
                  * macroShade;

    s.albedo *= cavityAO * toneMod;
    // Crisp sunlit chalk/mineral bevel highlight along chiseled block corners.
    float edgeCatch = ridgeMask * nearDetail * wallMask * smoothstep(0.10, 0.72, s.normal.y + 0.38);
    s.albedo *= 1.0 + 0.11 * edgeCatch;
    s.rough = clamp(mix(s.rough, 0.96, (1.0 - crackAO) * 0.68 * nearDetail + overhang * 0.38 * midStrata), 0.15, 0.98);
    s.height = clamp(s.height + (shelfLip - 0.45) * 0.18 * wallMask * midStrata
                              + (crackAO - 0.5) * 0.20 * wallMask * nearDetail, 0.0, 1.0);

    // Ecological upward-ledge moss/lichen cushions in verdant regions
    // (Fieldlands = 1, Mirelands = 2, Jubilife Village = 6).
    // Crisp horizontal shelf moss caps contrasting cleanly with vertical stone faces.
    if (area == 1 || area == 2 || area == 6) {
        float footFade = smoothstep(0.32, 0.06, grassEdge);
        float dapple = 0.62 * cliffValueNoise3(worldPos * 0.48 + vec3(3.1, 1.7, 5.3))
                     + 0.38 * cliffValueNoise3(worldPos * 1.45 + vec3(8.7, 2.3, 1.1));
        float ledgeUp = smoothstep(0.44, 0.72, s.normal.y + 0.14 * shelfLip * midStrata);
        float creviceNest = (1.0 - crackAO) * 0.22 * nearDetail * smoothstep(0.20, 0.55, s.normal.y);
        float rawMoss = ledgeUp * 0.92 + creviceNest + (dapple - 0.46) * 0.52;
        float mossDistAtten = 0.45 + 0.55 * (1.0 - smoothstep(45.0, 150.0, dist));
        float areaStrength = area == 1 ? 0.76 : (area == 2 ? 0.54 : 0.52);
        float mossAmt = smoothstep(0.48, 0.72, rawMoss) * footFade * areaStrength * mossDistAtten * wallMask;

        if (mossAmt > 0.005) {
            vec3 mossDeep = area == 1 ? vec3(0.048, 0.092, 0.015)
                          : (area == 2 ? vec3(0.068, 0.072, 0.022) : vec3(0.054, 0.094, 0.024));
            vec3 mossBright = area == 1 ? vec3(0.132, 0.184, 0.042)
                            : (area == 2 ? vec3(0.134, 0.112, 0.042) : vec3(0.126, 0.168, 0.054));
            vec3 mossCol = mix(mossDeep, mossBright, dapple) * groundMacroTone(worldPos.xz * 1.1);
            s.albedo = mix(s.albedo, mossCol, mossAmt);
            vec3 pillowN = normalize(s.normal + vec3((dapple - 0.5) * 0.20, 0.28, (0.5 - dapple) * 0.20));
            s.normal = normalize(mix(s.normal, pillowN, mossAmt * 0.48));
            s.rough = mix(s.rough, 0.95, mossAmt);
        }
    }

    // Crisp alpine snow shelves & distant mountain snow chutes (Highlands = 4, Icelands = 5).
    if (area == 4 || area == 5) {
        float snowNoise = 0.65 * cliffValueNoise3(worldPos * 0.085 + vec3(2.3, 0.7, 4.1))
                        + 0.35 * cliffValueNoise3(worldPos * 0.32 + vec3(7.4, 3.2, 1.9));
        float elevGate = area == 5 ? 1.0 : smoothstep(22.0, 92.0, worldPos.y + dist * 0.22);
        float chuteBoost = (0.14 * max(0.0, ribWave) + 0.12 * shelfLip * midStrata) * (0.4 + 0.6 * macroBand);
        float ledgeSnow = smoothstep(area == 5 ? 0.38 : 0.48, area == 5 ? 0.72 : 0.78,
                                     s.normal.y + (snowNoise - 0.46) * 0.30 + chuteBoost);
        float snowAmt = ledgeSnow * elevGate * (area == 5 ? 0.80 : 0.62) * sculptMask;
        if (snowAmt > 0.005) {
            vec3 snowCol = mix(vec3(0.74, 0.80, 0.89), vec3(0.84, 0.88, 0.95), snowNoise)
                         * groundMacroTone(worldPos.xz * 0.5);
            s.albedo = mix(s.albedo, snowCol, snowAmt);
            vec3 softSnowN = normalize(mix(s.normal, normalize(baseN + vec3(0.0, 0.35, 0.0)), 0.45));
            s.normal = normalize(mix(s.normal, softSnowN, snowAmt * 0.65));
            s.rough = mix(s.rough, 0.84, snowAmt);
        }
    }
}

// Faceted painterly boulder plane & lichen/moss dapple helper for rock.frag.glsl.
// Breaks smooth boulder meshes into crisp chiseled stone planes with subtle
// warm/cool value steps, crevice AO, scattered sage/moss dapples, and alpine
// snow dusting while preserving Coastlands/Fieldlands/Village palette harmony.
void sculptFacetedRock(vec3 worldPos, vec3 baseN, float dist, int area,
                       vec3 origAlb, float rockSeed, inout GroundSample s) {
    float nearFacet = 1.0 - smoothstep(28.0, 85.0, dist);
    if (nearFacet <= 0.005) return;

    // Medium-broad chiseled boulder planes (~1.15 m cell size, shifted per rock origin).
    vec3 seedOff = vec3(rockSeed * 17.3, rockSeed * 9.1, rockSeed * 23.7);
    CliffFacet f = cliffWorleyFacets(worldPos * 0.86 + seedOff);

    // Push boulder normals toward broad chiseled planes while preserving macro silhouette.
    vec3 planeDir = f.planeN;
    if (dot(planeDir, baseN) < 0.0) planeDir = -planeDir;
    vec3 chiseledN = normalize(mix(baseN, planeDir, 0.44));

    float crackAO = smoothstep(0.015, 0.14, f.edgeDist);
    float bevelBand = 1.0 - smoothstep(0.03, 0.15, f.edgeDist);
    float ridgeLip = smoothstep(0.05, 0.14, f.edgeDist) * (1.0 - smoothstep(0.14, 0.26, f.edgeDist));

    s.normal = normalize(mix(s.normal, chiseledN, 0.56 * nearFacet)
                         + f.bevelN * (0.20 * bevelBand * nearFacet));

    // Painterly per-facet value step + warm sunlit / cool shadow temperature shift.
    float facetVal = mix(0.92, 1.09, f.cellTone);
    vec3 tempTint = mix(vec3(0.96, 0.98, 1.04), vec3(1.03, 1.01, 0.97), smoothstep(0.20, 0.78, s.normal.y));
    float occ = mix(0.78, 1.03, crackAO);
    s.albedo *= mix(vec3(1.0), tempTint * (facetVal * occ), nearFacet);
    // Crisp chalky mineral edge bevel highlight on sharp boulder corners.
    s.albedo *= 1.0 + 0.085 * ridgeLip * nearFacet * smoothstep(0.08, 0.80, s.normal.y + 0.28);
    s.rough = clamp(mix(s.rough, 0.95, (1.0 - crackAO) * 0.50 * nearFacet), 0.15, 0.98);
    s.height = clamp(s.height + (crackAO - 0.5) * 0.16 * nearFacet, 0.0, 1.0);

    // Subtle painterly lichen & moss dapples on neutral boulders in verdant areas
    // (Fieldlands = 1, Mirelands = 2, Village = 6), matching reference mossy stones
    // while keeping Coastlands (3) and neutral stone brightness well within palette.
    if (area == 1 || area == 2 || area == 6) {
        float dappleLo = cliffValueNoise3(worldPos * 1.35 + seedOff * 0.3);
        float dappleHi = cliffValueNoise3(worldPos * 3.80 + vec3(4.1, 2.7, 6.3));
        float dapple = 0.65 * dappleLo + 0.35 * dappleHi;
        // Favor upper shoulders and tilted side facets (avoid painting flat uniform green).
        float shoulder = smoothstep(0.15, 0.68, s.normal.y) * (0.65 + 0.35 * (1.0 - crackAO));
        float lichenMask = smoothstep(0.60, 0.79, dapple + (shoulder - 0.5) * 0.24) * nearFacet;
        float strength = area == 1 ? 0.36 : (area == 2 ? 0.28 : 0.26);
        float amt = lichenMask * strength;
        if (amt > 0.005) {
            // Soft sage-olive painterly lichen (stays harmonious with warm stone).
            vec3 lichenCol = area == 2
                ? mix(vec3(0.15, 0.16, 0.08), vec3(0.24, 0.22, 0.12), dappleHi)
                : mix(vec3(0.14, 0.20, 0.09), vec3(0.24, 0.30, 0.15), dappleHi);
            s.albedo = mix(s.albedo, lichenCol, amt);
            s.rough = mix(s.rough, 0.94, amt);
        }
    }

    // Subtle snow dusting on upward faceted boulder ledges in Icelands (5) & high Highlands (4)
    // when the boulder is not a glossy cyan glacial ice outcrop.
    if (area == 4 || area == 5) {
        float isIce = smoothstep(0.05, 0.14, origAlb.b - origAlb.r);
        if (isIce < 0.35) {
            float sn = 0.60 * cliffValueNoise3(worldPos * 1.1 + vec3(1.7, 4.3, 2.9))
                     + 0.40 * cliffValueNoise3(worldPos * 3.1);
            float dustMask = smoothstep(area == 5 ? 0.52 : 0.64, area == 5 ? 0.80 : 0.88,
                                        s.normal.y + (sn - 0.5) * 0.26)
                           * (1.0 - isIce) * nearFacet * (area == 5 ? 0.45 : 0.28);
            if (dustMask > 0.005) {
                vec3 dustCol = vec3(0.79, 0.84, 0.91) * (0.94 + 0.10 * sn);
                s.albedo = mix(s.albedo, dustCol, dustMask);
                s.rough = mix(s.rough, 0.85, dustMask);
            }
        }
    }
}
#endif
