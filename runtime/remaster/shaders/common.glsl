// Same std140 layout as RemasterFrame in remaster.h.
layout(std140, set = 1, binding = 24) uniform RemasterFrame {
    vec4 time, eye, sun_dir, sun, ambient;
    vec4 body[8], ring[8];
    vec4 shallow, deep, foam, look, look2;
} frame;

#define LAYER(n) ((int(frame.look2.w) & (1 << (n))) != 0)

// ---------- Painted water: the portable core. Metres and seconds. ----------
// p  = world position on the surface (x,z)      t  = time
// px = size of one screen pixel on the surface, in metres (keeps edges smooth)

// Evaluate the four corners together. In the original hash q.z equals q.x.
vec4 hash(vec2 i){
#ifdef WATER_FAST
    // A smaller integer hash for handheld GPUs. No extra texture binding.
    const uint a = 0x9e3779b9u, b = 0x85ebca6bu;
    uvec2 seed = uvec2(ivec2(i));
    uvec4 h = seed.x*a + seed.y*b + uvec4(0u, a, b, a+b);
    h = (h ^ (h >> 16u))*0x7feb352du;
    return vec4(h >> 8u) * (1./16777216.);
#else
    vec4 x = i.x + vec4(0,1,0,1), y = i.y + vec4(0,0,1,1);
    x = fract(x*.1031);
    y = fract(y*.1031);
    vec4 d = x*(y+33.33) + y*(x+33.33) + x*(x+33.33);
    x += d;
    y += d;
    return fract((x+y)*x);
#endif
}
// Soft cloudy noise from 0 to 1. Every layer is painted with this one brush.
float wash(vec2 p){
    vec2 i = floor(p), f = fract(p);
    f = f*f*(3.-2.*f);
    vec4 h = hash(i);
    vec2 row = mix(h.xz, h.yw, f.x);
    return mix(row.x, row.y, f.y);
}

// 1. DEPTH. 0 at the shore, 0.5 at halfDepth, close to 1 in deep water.
float depthMix(float depth, float halfDepth){
    return 1.-exp2(-pow(max(depth,0.)/halfDepth, 1.5));
}

// 2. FOAM. gap = distance to the nearest thing that touches the water.
// keep = how much survives in the breaks: 0.05 for banks, 0.55 for bodies.
float foamCover(float gap, float width, float keep, vec2 p, float t, float px){
    vec2  drift  = vec2(.13,-.08)*t;
    float curl   = wash(3.*p+drift)-.5;
#ifdef WATER_FAST
    float fleck = 0.;
#else
    float fleck  = wash(10.*p-1.6*drift+curl)-.5;
#endif
    float swell  = wash(2.*p-.7*drift)-.5;
    float pulse  = sin(1.7*t+6.283*(.35*p.x+.35*p.y+swell));
    float breaks = smoothstep(-.12,.14, curl+.36*swell+.14*fleck+.16*pulse);
    float arc    = width*clamp(.64+.82*curl+.43*fleck+.33*pulse, .12, 1.2);
    float solid  = 1.-smoothstep(arc-px, arc+px, gap);
    float lace   = 1.-smoothstep(.07*width, .29*width+px, abs(gap-arc));
    float cover = max(solid*mix(keep,.95,breaks), lace*smoothstep(-.35,.1,.6*curl+.25*pulse));
    // Each wave leaves wet sand between the scallops. Keep the body
    // collar even when the tide has drawn back from the bank.
    if (keep < .5) {
        cover *= smoothstep(-.7,.35, .56*pulse + curl + swell);
        float torn = smoothstep(-.36,-.07, fleck + .28*curl);
        cover *= (.28+.72*torn) * (1.-.62*smoothstep(.18*arc, arc+px, gap));
    }
    return cover;
}

// One tapered stroke per selected cell. Offset the centre and vary the
// angle and length independently so nearby glints don't form parallel rows.
float strokeLight(vec2 st, float soft, float threshold){
    // The lower corner in this row is the upper corner in the previous
    // one. Suppress a neighbouring stroke without another noise lookup.
    vec4 h = hash(floor(st)*vec2(3.,1.));
    vec2 q = fract(st)-.5-(h.xy-.5)*vec2(.24,.52);
    float along = q.x / (.075+.305*h.z);
    float across = q.y + q.x*(h.x-.5)*.7 + .038*along*along;
    float radius = .073+.064*h.y;
    float width = radius*max(0.,1.-along*along);
    float fade = smoothstep(.6*soft, 1.25*soft, radius);
    fade *= 1.-smoothstep(.55,.76,h.y);
    return fade * smoothstep(threshold-.08, threshold+.11, h.w)
         * (1.-smoothstep(width-soft, width+soft, abs(across)))
         * (1.-smoothstep(.72,1.,abs(along)));
}

// 3. GLINTS. toSun = 1 when you look along the water towards the sun.
float glints(vec2 p, float t, float toSun, float px, vec2 flow){
    vec2  drift   = vec2(.10,.07)*t;
    float patchy  = wash(.8*p+drift);
#ifdef WATER_FAST
    float swell = patchy;
#else
    float swell   = wash(vec2(1.6*p.x-.8*p.y, 1.6*p.y+.9*p.x)+1.3*drift+patchy);
#endif
    vec2 stroke = vec2(.39*p.x+1.47*p.y, -4.3*p.x+1.24*p.y)
                + vec2(1.5*drift.x, 3.*drift.y+.34*swell);
    // Cross-fade two phases so a varying current cannot stretch strokes
    // indefinitely. Still water uses the original single sample.
    // The current always moves downstream, even when the long drift loops.
    float phase = fract(frame.time.x*.25);
    vec2 advection = vec2(.39*flow.x+1.47*flow.y, -4.3*flow.x+1.24*flow.y);
    float path    = smoothstep(.8,.997, toSun+.11*(swell-.5));
    float cluster = smoothstep(.64,.82, patchy+.2*(swell-.5)+.19*path);
    if (cluster <= 0.) return 0.;
    float soft    = max(.025, 2.5*px);
    float threshold = .71-.18*(swell-.5)-.05*path;
    float streak = strokeLight(stroke-phase*advection, soft, threshold);
    if (dot(flow,flow) > 0.) {
        float next = strokeLight(stroke-fract(phase+.5)*advection, soft, threshold);
        streak = mix(streak, next, abs(2.*phase-1.));
    }
    return streak*cluster*(1.-smoothstep(.12,.4,soft));
}

// 4. BROAD PATCHES. size = about 5.6 m. 0 is the cool side, 1 the sunny side.
float broadLight(vec2 p, float t, float size){
    vec2 q = p/size, drift = vec2(.030,-.022)*t;
#ifdef WATER_FAST
    return smoothstep(.24,.73, wash(q+drift));
#else
    return smoothstep(.24,.73, .72*wash(q+drift)+.28*wash(2.*q-drift));
#endif
}

// 6. RINGS. ring = centre x, centre z, birth time, strength (0 = unused).
// Returns height in metres, then the slope that tilts the reflection.
vec3 ringWave(vec4 ring, vec2 p, float t){
    float age = (t-ring.z)/1.4;                      // lives 1.4 s
    if (ring.w<=0. || age<0. || age>=1.) return vec3(0.,0.,0.);
    vec2  d = p-ring.xy;
    float r = max(length(d),.001);
    float radius = .12+1.8*age;                      // travels 1.8 m
    vec2  w = vec2(.085,.19);                        // crest, then a wider dip
    vec2  q = vec2(r-radius, r-radius+.25)/w;
    vec2  k = max(vec2(0.,0.), 1.-q*q);
    vec2  power = vec2(1.,-.54)*.03*ring.w*(1.-age)*(1.-age);
    return vec3(dot(power,k*k), d/r*dot(power,4.*q*k/w));
}

// Distance to the two closest bubbles. The difference draws a connected
// web, and the first distance rounds the corners where strands meet.
vec2 cells(vec2 u){
    vec2 base = floor(u), f = fract(u);
#ifdef WATER_FAST
    vec4 seed = hash(base);
    vec4 x = f.x - vec4(0,1,0,1) + .54*(seed-.5);
    vec4 y = f.y - vec4(0,0,1,1) + .54*(fract(seed*37.)-.5);
    vec4 d = x*x+y*y;
    vec2 lo = min(d.xy,d.zw), hi = max(d.xy,d.zw);
    return sqrt(vec2(min(lo.x,lo.y), min(max(lo.x,lo.y), min(hi.x,hi.y))));
#else
    uvec2 seed = uvec2(ivec2(base));
    uvec3 key = (seed.x + uvec3(-1,0,1))*0x9e3779b9u + (seed.y-1u)*0x85ebca6bu;
    vec2 best = vec2(10.);
    for (int row = -1; row <= 1; ++row) {
        uvec3 h = (key ^ (key >> 16u))*0x7feb352du;
        key += 0x85ebca6bu;
        vec3 x = vec3(-1,0,1) + (.14-f.x) + vec3(h >> 16u)*(.72/65536.);
        vec3 y = (float(row)+.14-f.y) + vec3(h & 65535u)*(.72/65536.);
        vec3 d = x*x+y*y;
        float lo = min(d.x,d.y), hi = max(d.x,d.y);
        float first = min(lo,d.z), second = min(hi,max(lo,d.z));
        best = vec2(min(first,best.x), min(min(second,best.y),max(first,best.x)));
    }
    return sqrt(best);
#endif
}

// Two unevenly spaced crests approach the bank at 7.5 cm/s. Their phase
// wraps evenly at 8192 s, so the long drift reversal never reverses the tide.
float outerFoam(vec2 p, float t, float px, float gap, float arc){
    float x = gap/frame.sun.w;
    if (x >= 1. || px >= .10) return 0.;
    float bend = sin(dot(p,vec2(1.37,.82))-.32*t);
    float swell = wash(.38*p + vec2(.017,-.009)*t);
    float streak = wash(.89*p + vec2(-.051,.028)*t);
    float distance;
    float width;
    if (arc >= 0.) {
        // Only one broken arc close to a post, rock or wading body.
        distance = abs(gap - min(.18,frame.sun.w*.16)*(.84+.15*bend));
        streak *= arc;
        width = .045;
    } else {
        float phase = x + fract(frame.time.x/16.) + .42*swell + .022*bend;
        vec2 crest = abs(fract(phase + vec2(.5,.055+.025*bend))-.5);
        distance = min(crest.x,crest.y)*frame.sun.w;
        width = mix(.047,.090,smoothstep(.01,.22,gap))*(1.-.55*x);
        streak += .10*bend - .28*x;
    }
    float taper = smoothstep(.17,.52,streak);
    float soft = .014+px;
    width *= taper;
    float line = 1.-smoothstep(width-soft,width+soft,distance);
    return line*taper*frame.ambient.w*(1.-smoothstep(.66,1.,x))*(1.-smoothstep(.024,.075,px));
}

// 7. Light on the bed. Warp the network separately from the surface foam.
float bedLight(vec2 p, float t, float size){
    vec2 u = vec2(p.x-.34*p.y,p.y+.29*p.x)*17.2/size + vec2(.048,-.055)*t;
    float patchLight = wash(p*.79 + vec2(.063,.049)*t);
    u += .21*sin(1.86*u.yx+vec2(.28,-.23)*t) + .73*patchLight;
#ifndef WATER_FAST
    u += .09*sin(u*1.52 + u.yx*2.05 - .17*t);
#endif
    vec2 d = cells(u);
    float knot = smoothstep(.44,.73,d.x);
    float edge = d.y-d.x;
    float beam = exp2(-78.*edge*edge);
    return smoothstep(.24,.70,patchLight)*((.58+.65*knot)*beam+.49*knot);
}

#if !defined(WATER_FAST) && !defined(WATER_NO_PEBBLES)
// 8. Riverbed pebbles & sharpened refracted caustics (0 VRAM, 100% procedural).
// Gated at runtime by LAYER(1) && LAYER(7) && !LAYER(0) (bit 0 = kill switch).
struct PebbleCell {
    float height;
    float ao;
    float edge;
    vec2  slope;
    vec4  id;
};

struct PebbleBed {
    vec3  albedo;
    vec3  normal;
    float ao;
    float height;
    float coverage;
};

// Single 3x3 integer-hash Voronoi layer shaped into smooth oval river stones.
PebbleCell pebbleCell(vec2 u, float coverage) {
    vec2 base = floor(u), f = fract(u);
    uvec2 seed = uvec2(ivec2(base));
    float d1 = 10., d2nd = 10.;
    vec2 bestDiff = vec2(0.);
    uint bestKey = 0u;
    for (int ry = -1; ry <= 1; ++ry) {
        for (int rx = -1; rx <= 1; ++rx) {
            uvec2 cell = seed + uvec2(ivec2(rx, ry));
            uint key = cell.x * 0x9e3779b9u + cell.y * 0x85ebca6bu;
            uint h1 = (key ^ (key >> 16u)) * 0x7feb352du;
            h1 ^= h1 >> 15u;
            vec2 jitter = vec2(float(h1 >> 16u), float(h1 & 65535u)) * (.72 / 65536.);
            vec2 center = vec2(float(rx), float(ry)) + .14 + jitter;
            vec2 diff = f - center;
            float d2 = dot(diff, diff);
            if (d2 < d1) {
                d2nd = d1;
                d1 = d2;
                bestDiff = diff;
                bestKey = h1;
            } else if (d2 < d2nd) {
                d2nd = d2;
            }
        }
    }
    uint h2 = bestKey * 0x846ca68bu;
    h2 ^= h2 >> 16u;
    float r = sqrt(max(d1, 0.));
    float edge = sqrt(max(d2nd, d1)) - r;
    vec4 id = vec4(float(bestKey >> 16u), float(bestKey & 65535u),
                   float(h2 >> 16u), float(h2 & 65535u)) * (1. / 65536.);
    // Organic elongation so cobbles read as water-worn oval stones, not polygons.
    float ang = id.x * 6.2831853;
    float ca = cos(ang), sa = sin(ang);
    vec2 local = vec2(ca * bestDiff.x - sa * bestDiff.y,
                      sa * bestDiff.x + ca * bestDiff.y);
    float aspect = mix(.78, 1., id.y);
    vec2 oval = vec2(local.x * aspect, local.y / aspect);
    float rad = length(oval);
    float cov = clamp(coverage, .05, 1.);
    float lo = 1. - cov;
    float present = smoothstep(lo, lo + .16, id.w);
    float radius = mix(.42, .56, id.z) * mix(.52, 1., present);
    float radial = clamp(1. - (rad * rad) / max(radius * radius, .01), 0., 1.);
    float bevel = smoothstep(.014, mix(.062, .120, 1. - id.z), edge);
    float raw = radial * bevel * present;
    float h = sqrt(max(raw, 0.));
    float shoulder = (1. - h) * smoothstep(.02, .26, h);
    vec2 dir = bestDiff / max(r, .015);
    PebbleCell outCell;
    outCell.height = h;
    outCell.edge = edge;
    outCell.slope = dir * (.92 * shoulder);
    outCell.ao = mix(.26, 1., smoothstep(0., .14, edge) * (.22 + .78 * smoothstep(0., .42, h)));
    outCell.id = id;
    return outCell;
}

vec3 pebbleStoneTone(vec4 id, vec3 stoneA, vec3 stoneB, vec3 stoneC) {
    vec3 c = mix(stoneA, stoneB, smoothstep(.14, .84, id.z));
    c = mix(c, stoneC, smoothstep(.62, .94, id.x) * .85);
    return c * mix(.74, 1.24, id.y);
}

// Area-matched mineral palettes (linear RGB):
// 0/1/6 Fieldlands & Village (river slate & warm river stone),
// 2 Mirelands (mossy warm cobbles), 3 Coastlands (bright sand & coastal pebbles),
// 4 Highlands (canyon ochre & mountain slate), 5 Icelands (cold alpine stones).
void pebblePalette(int area, out vec3 stoneA, out vec3 stoneB, out vec3 stoneC,
                   out vec3 sandCol, out vec3 mossCol, out float mossAmt, out float cobbleCov) {
    if (area == 2) {
        stoneA = vec3(.17, .15, .10);
        stoneB = vec3(.31, .27, .14);
        stoneC = vec3(.38, .34, .23);
        sandCol = vec3(.07, .075, .048);
        mossCol = vec3(.14, .27, .065);
        mossAmt = .48;
        cobbleCov = .86;
    } else if (area == 3) {
        stoneA = vec3(.22, .27, .30);
        stoneB = vec3(.44, .38, .26);
        stoneC = vec3(.54, .51, .43);
        sandCol = vec3(.30, .26, .18);
        mossCol = vec3(.13, .23, .12);
        mossAmt = .10;
        cobbleCov = .66;
    } else if (area == 4) {
        stoneA = vec3(.15, .17, .21);
        stoneB = vec3(.39, .24, .13);
        stoneC = vec3(.46, .39, .29);
        sandCol = vec3(.14, .105, .070);
        mossCol = vec3(.12, .20, .08);
        mossAmt = .12;
        cobbleCov = .93;
    } else if (area == 5) {
        stoneA = vec3(.16, .21, .27);
        stoneB = vec3(.31, .35, .40);
        stoneC = vec3(.48, .52, .56);
        sandCol = vec3(.085, .105, .135);
        mossCol = vec3(.14, .19, .18);
        mossAmt = .04;
        cobbleCov = .90;
    } else {
        stoneA = vec3(.15, .20, .24);
        stoneB = vec3(.35, .29, .19);
        stoneC = vec3(.46, .44, .37);
        sandCol = vec3(.10, .092, .068);
        mossCol = vec3(.12, .26, .075);
        mossAmt = .28;
        cobbleCov = .92;
    }
}

// Strict depth, footprint, steep-wall, structure and wading-body guards.
// Guarantees 0 on steep underwater walls, piers/boats, wading characters,
// dry/deep water (<= 0.02 m or >= 2.2 m), and distant water (px >= 0.14 m).
float pebbleWeight(float depth, float pigment, float steep, float gap, float signedBody,
                   float px, float eyeY, float fog, float waterAlpha) {
    if (depth <= .02 || depth >= 2.2 || px >= .14 || gap >= 1e5 || eyeY <= .04 || waterAlpha >= .995)
        return 0.;
    float depthFade  = smoothstep(.02, .18, depth) * (1. - smoothstep(1.15, 2.2, depth));
    float pxFade     = 1. - smoothstep(.035, .14, px);
    float steepGuard = 1. - smoothstep(.18, .62, steep);
    float objGuard   = (1. - smoothstep(.10, .34, pigment - depth))
                     * (1. - smoothstep(.28, .65, depth - pigment));
    float bodyGuard  = smoothstep(.05, .32, signedBody);
    float angleGuard = smoothstep(.04, .18, eyeY);
    return depthFade * pxFade * steepGuard * objGuard * bodyGuard * angleGuard * (1. - fog);
}

// 2-layer procedural rounded cobble + fine gravel riverbed with mossy stones & crevice AO.
PebbleBed riverbedPebbles(vec2 bedXZ, int area, float px, float oceanSand) {
    vec3 stoneA, stoneB, stoneC, sandCol, mossCol;
    float mossAmt, baseCov;
    pebblePalette(area, stoneA, stoneB, stoneC, sandCol, mossCol, mossAmt, baseCov);
    // Keep sandy ocean beaches brighter and more open than cobble rivers.
    sandCol = mix(sandCol, vec3(.28, .25, .18), oceanSand * .65);
    float bar = wash(bedXZ * .38);
    float cobbleCov = clamp(baseCov * mix(.62, 1.12, bar) * mix(1., .48, oceanSand), .12, .98);
    float gravelCov = clamp(mix(.78, .95, bar) * mix(1., .55, oceanSand), .20, .96);
    vec2 warp = vec2(wash(bedXZ * .55), wash(bedXZ * .55 + vec2(17.3, 9.1))) - .5;
    PebbleCell cobble = pebbleCell((bedXZ + warp * .18) * 2.55, cobbleCov);
    vec3 cobbleRgb = pebbleStoneTone(cobble.id, stoneA, stoneB, stoneC);
    float mossPatch = wash(bedXZ * .45 + vec2(5.7, 13.2));
    float mossCell = smoothstep(1. - mossAmt, 1. - mossAmt * .25 + .08,
                                cobble.id.w * .65 + mossPatch * .55);
    float mossCover = mossCell * smoothstep(.22, .75, cobble.height) * .72 * (1. - oceanSand * .75);
    cobbleRgb = mix(cobbleRgb, mossCol * mix(.85, 1.20, cobble.id.y), mossCover);

    float fineFade = 1. - smoothstep(.018, .085, px);
    float gravelH = 0.;
    vec3 gravelRgb = sandCol;
    vec2 gravelSlope = vec2(0.);
    float gravelAO = .58;
    // Skip Layer 2 cleanly wherever a cobble crown already dominates (cobble.height >= 0.70).
    if (fineFade > .01 && cobble.height < .70) {
        vec2 rotXZ = vec2(.8 * bedXZ.x - .6 * bedXZ.y, .6 * bedXZ.x + .8 * bedXZ.y);
        PebbleCell gravel = pebbleCell(rotXZ * 6.8 + vec2(4.2, -7.9), gravelCov);
        gravelH = gravel.height * .55 * fineFade;
        gravelRgb = pebbleStoneTone(gravel.id, stoneA, stoneB, stoneC) * .92;
        gravelSlope = vec2(.8 * gravel.slope.x + .6 * gravel.slope.y,
                          -.6 * gravel.slope.x + .8 * gravel.slope.y) * (.65 * fineFade);
        gravelAO = mix(.62, gravel.ao, fineFade);
    }

    float cobbleMask = smoothstep(gravelH - .10, gravelH + .14, cobble.height);
    float stoneH = max(cobble.height, gravelH);
    float stoneCover = smoothstep(.04, .26, stoneH);
    vec3 activeStone = mix(gravelRgb, cobbleRgb, cobbleMask);
    vec2 activeSlope = mix(gravelSlope, cobble.slope, cobbleMask);
    float cobbleFootAO = mix(.54, 1., clamp(smoothstep(.02, .30, cobble.height)
                                          + (1. - smoothstep(0., .16, cobble.edge)) * .14, 0., 1.));
    float activeAO = mix(gravelAO * cobbleFootAO, cobble.ao, cobbleMask);
    activeAO = mix(.48, activeAO, stoneCover);

    float grain = mix(.5, wash(bedXZ * 14.), 1. - smoothstep(.012, .055, px));
    vec3 sandRgb = sandCol * mix(.84, 1.16, grain);
    float normalFade = 1. - smoothstep(.025, .11, px);

    PebbleBed outBed;
    outBed.albedo = mix(sandRgb, activeStone, stoneCover);
    outBed.normal = normalize(vec3(activeSlope.x * normalFade, 1., activeSlope.y * normalFade));
    outBed.ao = clamp(activeAO, .25, 1.);
    outBed.height = stoneH;
    outBed.coverage = stoneCover;
    return outBed;
}

// Sharpened dancing underwater caustic filaments (frozen cleanly at t = 0 under CEUS_REMASTER_STILL=1).
float riverCaustics(vec2 p, float t, float size) {
    vec2 u = vec2(p.x - .34 * p.y, p.y + .29 * p.x) * (19.5 / size) + vec2(.055, -.062) * t;
    float patchLight = wash(p * .79 + vec2(.063, .049) * t);
    u += .24 * sin(1.92 * u.yx + vec2(.31, -.26) * t) + .70 * patchLight;
    u += .10 * sin(u * 1.58 + u.yx * 2.12 - .19 * t);
    vec2 d = cells(u);
    float edge = d.y - d.x;
    float knot = smoothstep(.42, .72, d.x);
    float filament = exp2(-150. * edge * edge);
    float halo = exp2(-42. * edge * edge);
    return smoothstep(.18, .68, patchLight) * ((.88 + .72 * knot) * filament + .20 * halo + .28 * knot * halo);
}
#endif

// ---------- ALL LAYERS TOGETHER. Returns colour and opacity. ----------
struct Water {
    vec3  shallow, deep, foam;      // colours of the area (linear light)
    vec3  sun, ambient, sunDir;     // the game's own light
    float halfDepth;                // depth in m where the colour is half deep
    float shoreAlpha, deepAlpha;    // how solid the water is: 0.26 and 0.98
    float foamWidth;                // 0.09 m
    float shimmer, reflection;      // 1.0 and 0.89
    vec2  flow;                     // game current in world xz
};
// eye      = direction from the surface to the camera, y is up
// depth    = water depth under this pixel, metres
// gapBank  = distance to the shore;  gapBody = distance to characters, rocks
// ring     = sum of ringWave() for the active rings, or zero
// mirrored = colour of the reflected scene or sky
vec4 paintWater(Water w, vec2 p, vec3 eye, float depth, float gapBank, float gapBody,
                vec3 ring, vec3 mirrored, float t, float px, float shoreFade, float outer){
    vec3  light   = .62*w.sun+.75*w.ambient;
    float density = LAYER(1) ? depthMix(depth,w.halfDepth) : .55;
    vec3  paint   = mix(w.shallow,w.deep,density)*light;
    float alpha   = 1.;
    if (LAYER(1)) {
        float low = 1.-smoothstep(.06,.86,eye.y);    // more solid at a low angle
        float baseAlpha = mix(w.shoreAlpha,w.deepAlpha,density);
        float angleLift = .82*low*low;
#if !defined(WATER_FAST) && !defined(WATER_NO_PEBBLES)
        if (LAYER(7) && !LAYER(0)) {
            // Crystal-clear shallow rivers: lower mid-angle turbidity while
            // preserving grazing reflections, shoreline foam and deep richness.
            float shallowClarity = (1.-smoothstep(.18,1.55,depth))
                                 * smoothstep(.08,.34,eye.y);
            baseAlpha *= mix(1., .42, shallowClarity);
            angleLift *= mix(1., .40, shallowClarity);
        }
#endif
        alpha = mix(baseAlpha, 1., angleLift);
        alpha *= smoothstep(0., .038, depth);
    }
    float b = .5;
    if (LAYER(4)) {
        b = broadLight(p,t,frame.look2.x);
        // Let the bed carry most of the moving light in shallow water.
        // A whole beach can otherwise brighten at once under a wide patch.
        b = mix(.44, b, .17+.83*smoothstep(.64,.96,density));
        b = mix(b, .5, smoothstep(.06, .25, px/frame.look2.x));
        paint *= mix(vec3(.50,.68,.90), vec3(1.30,1.30,1.16), b);
        paint += w.shallow*.16*b*density*light;
    }
    if (LAYER(5)) {
        float g = w.reflection*(1.-smoothstep(.05,.62,eye.y));
        paint = mix(paint,mirrored*(1.+.38*(b-.5)),g);
        alpha = mix(alpha,1.,g*.75*smoothstep(0., .038, depth));
    }
    float brightness = dot(w.sun,vec3(.33,.33,.33));
    float glintPx = px * mix(.5, 1., smoothstep(.06, .4, eye.y));
    if (LAYER(3) && glintPx < .16 && w.shimmer > 0. && depth > .35) {
        float toSun = dot(-normalize(eye.xz+vec2(.0001,0.)), normalize(w.sunDir.xz+vec2(.0001,0.)));
        float g = glints(p,t,toSun,glintPx,w.flow)*w.shimmer*smoothstep(.35, 1.25, depth);
        vec3  c = mix(vec3(1.1,1.2,1.25), vec3(1.7,1.55,1.25), smoothstep(.7,1.,toSun));
        paint += c*g*(.25+.95*brightness);
        alpha = mix(alpha,1.,min(1.,g));
    }
    if (LAYER(6)) {
        float crest = max(ring.x,0.)*48.;
        paint *= max(.45, 1.+min(ring.x,0.)*40.);
        paint += w.foam*crest*.7;
        alpha = mix(alpha,1.,min(1.,crest));
    }
    if (outer > 0.) {
        paint = mix(paint, w.foam*(light*.54+.17), outer);
        alpha = mix(alpha, 1., outer);
    }
    if (LAYER(2) && min(gapBank,gapBody) <= w.foamWidth*1.4+px && px < w.foamWidth*1.4) {
        float foamReach = w.foamWidth*1.49+px;
        float bankFoam = (shoreFade > 0. && gapBank < foamReach)
                       ? shoreFade*foamCover(gapBank,w.foamWidth,.05,p,t,px) : 0.;
        float bodyFoam = gapBody < foamReach
                       ? foamCover(gapBody,w.foamWidth,.55,p,t,px) : 0.;
        float a = max(bankFoam, bodyFoam);
        a *= 1.-smoothstep(.5*w.foamWidth,1.4*w.foamWidth,px);
        a *= 1.-.52*outer;
        paint = mix(paint, w.foam*(light+.35), a);
        alpha = mix(alpha,1.,a);
    }
    return vec4(paint,alpha);
}
// Tilt for the reflection lookup, so mirrored shapes break up and move.
vec3 waterNormal(vec2 p, float t, vec3 ring){
#ifdef WATER_FAST
    vec2 w = vec2(wash(1.3*p+.12*t))-.5;
#else
    vec2 w = vec2(wash(1.3*p+.12*t), wash(vec2(.8*p.x+1.6*p.y,.8*p.x-2.4*p.y)-.12*t))-.5;
#endif
    w = w*vec2(.10,.22)+ring.yz*.8;
    return normalize(vec3(w.x,1.,w.y));
}

// Distance to the shore, worked out from the depth alone.
// Water depth divided by how fast the bed drops = metres to dry land.
float shoreGap(float depth, vec2 a, vec2 b, vec2 d, out float steep){
    vec2  slope = vec2(d.x*b.y-d.y*a.y, d.y*a.x-d.x*b.x)
                / max(1e-7, abs(a.x*b.y-a.y*b.x));
    // A cliff can be a body. Bound its reach so a submerged ledge cannot
    // turn a large depth derivative into a strip of white foam.
    steep = smoothstep(.8,2.5,length(slope));
    return depth/clamp(length(slope), .05, 2.5);
}
