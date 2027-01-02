#version 460
#include "grass_common.glsl"

layout(std140, set = 0, binding = 4) uniform View { mat4 viewProjection; };
layout(location = 0) in vec4 inPosScale; // world xyz, natural blade scale
layout(location = 1) in vec4 inNormEdge; // terrain normal xyz (length = growth of the tuft, 0..1), edge/density taper (0..1)

#if !REMASTER_DEPTH
layout(location = 0) out vec3 colour;
layout(location = 1) out vec3 worldNormal;
layout(location = 2) out vec4 rimData; // xy = blade edge UV, z = backlit rim warmth, w = material flag
#endif
invariant gl_Position;
precise gl_Position;

// Same tuftMesh (seed 308) as grass.vert.glsl so universal lawn blades match
// original painted short grass seamlessly in silhouette, motion and lighting.
const vec4 tuft[96] = vec4[](
    vec4(9.926055, -4.000000, 0.000000, 0.000000),
    vec4(14.217409, 14.846416, 4.508672, 0.450000),
    vec4(11.668068, 14.846416, 5.975720, 0.450000),
    vec4(17.108635, 33.729561, 12.481419, 1.000000),
    vec4(2.390352, -4.000000, 2.390475, 0.000000),
    vec4(8.800694, 15.581337, 1.930824, 0.450000),
    vec4(7.993242, 15.581337, 5.538711, 0.450000),
    vec4(16.691819, 35.479373, 5.591172, 1.000000),
    vec4(5.261926, -4.000000, -2.981995, 0.000000),
    vec4(10.443897, 15.070968, -0.814805, 0.450000),
    vec4(8.344962, 15.070968, 1.713154, 0.450000),
    vec4(15.101220, 34.264210, 5.187456, 1.000000),
    vec4(7.534119, -4.000000, 3.306065, 0.000000),
    vec4(11.794670, 21.090650, 4.489827, 0.450000),
    vec4(9.541569, 21.090650, 7.246081, 0.450000),
    vec4(14.996024, 48.596787, 9.405800, 1.000000),
    vec4(2.045910, -4.000000, -0.522985, 0.000000),
    vec4(6.405441, 17.878095, -4.138097, 0.450000),
    vec4(7.705388, 17.878095, -0.734783, 0.450000),
    vec4(13.973302, 40.947845, -5.078831, 1.000000),
    vec4(9.480178, -4.000000, -2.848766, 0.000000),
    vec4(14.092830, 17.591394, 2.420173, 0.450000),
    vec4(11.665908, 17.591394, 3.804118, 0.450000),
    vec4(17.573490, 40.265223, 11.343880, 1.000000),
    vec4(3.872170, -4.000000, 4.191784, 0.000000),
    vec4(9.327970, 19.457521, 8.763798, 0.450000),
    vec4(7.164137, 19.457521, 10.503045, 0.450000),
    vec4(14.286179, 44.708384, 17.148065, 1.000000),
    vec4(4.195814, -4.000000, -1.549386, 0.000000),
    vec4(7.124519, 21.087982, -5.398100, 0.450000),
    vec4(8.688385, 21.087982, -3.340117, 0.450000),
    vec4(13.030667, 48.590434, -8.263011, 1.000000),
    vec4(-2.698884, -4.000000, 7.430095, 0.000000),
    vec4(-9.333732, 13.004226, 9.482637, 0.450000),
    vec4(-9.621041, 13.004226, 6.866285, 0.450000),
    vec4(-18.838176, 29.343394, 9.202395, 1.000000),
    vec4(-10.839439, -4.000000, 9.929081, 0.000000),
    vec4(-17.960262, 12.886092, 9.591837, 0.450000),
    vec4(-16.516019, 12.886092, 5.616740, 0.450000),
    vec4(-26.074443, 29.062123, 4.393861, 1.000000),
    vec4(-7.842833, -4.000000, 4.373278, 0.000000),
    vec4(-7.428922, 12.787962, 10.027752, 0.450000),
    vec4(-10.301392, 12.787962, 9.482082, 0.450000),
    vec4(-10.276939, 28.828480, 17.186705, 1.000000),
    vec4(-6.656491, -4.000000, 9.328110, 0.000000),
    vec4(-11.870877, 12.306343, 12.311648, 0.450000),
    vec4(-12.655484, 12.306343, 9.006560, 0.450000),
    vec4(-20.005752, 27.681768, 12.497143, 1.000000),
    vec4(-10.976290, -4.000000, 6.922890, 0.000000),
    vec4(-9.090904, 10.962949, 10.842680, 0.450000),
    vec4(-13.380114, 10.962949, 10.547950, 0.450000),
    vec4(-11.593478, 24.483211, 15.904854, 1.000000),
    vec4(5.688839, -4.000000, -8.965481, 0.000000),
    vec4(7.517864, 14.713836, -11.505030, 0.450000),
    vec4(8.792372, 14.713836, -9.368870, 0.450000),
    vec4(11.560932, 33.413895, -12.468978, 1.000000),
    vec4(-2.312456, -4.000000, -6.125885, 0.000000),
    vec4(1.572314, 14.780811, -11.378949, 0.450000),
    vec4(3.686514, 14.780811, -8.714026, 0.450000),
    vec4(9.453902, 33.573359, -15.460653, 1.000000),
    vec4(1.251918, -4.000000, -14.252930, 0.000000),
    vec4(-3.672106, 18.008755, -18.273572, 0.450000),
    vec4(-0.795767, 18.008755, -20.271116, 0.450000),
    vec4(-7.047737, 41.258939, -26.203917, 1.000000),
    vec4(2.177554, -4.000000, -7.151976, 0.000000),
    vec4(-1.679313, 15.174001, -10.051172, 0.450000),
    vec4(2.382629, 15.174001, -11.972629, 0.450000),
    vec4(-2.169817, 34.509527, -16.342272, 1.000000),
    vec4(-3.622186, -4.000000, -9.746160, 0.000000),
    vec4(-6.209843, 13.846158, -12.669278, 0.450000),
    vec4(-2.062819, 13.846158, -13.325121, 0.450000),
    vec4(-4.846341, 31.347995, -17.486730, 1.000000),
    vec4(3.889095, -4.000000, -10.937667, 0.000000),
    vec4(5.621963, 12.942444, -14.569918, 0.450000),
    vec4(7.675520, 12.942444, -12.301143, 0.450000),
    vec4(10.459682, 29.196295, -16.884961, 1.000000),
    vec4(-0.006532, -4.000000, -6.014352, 0.000000),
    vec4(1.952746, 17.782543, -8.788183, 0.450000),
    vec4(3.373790, 17.782543, -6.340440, 0.450000),
    vec4(6.350135, 40.720339, -9.704732, 1.000000),
    vec4(9.960409, -4.000000, 11.111350, 0.000000),
    vec4(12.748483, 8.948868, 12.215422, 0.450000),
    vec4(9.359806, 8.948868, 14.049310, 0.450000),
    vec4(12.564541, 19.687781, 15.923293, 1.000000),
    vec4(5.599078, -4.000000, 13.784133, 0.000000),
    vec4(8.532502, 11.713163, 12.448638, 0.450000),
    vec4(8.606399, 11.713163, 14.943678, 0.450000),
    vec4(12.671393, 26.269436, 13.574668, 1.000000),
    vec4(9.018541, -4.000000, 5.400447, 0.000000),
    vec4(12.217928, 11.917050, 4.579838, 0.450000),
    vec4(11.234836, 11.917050, 7.849430, 0.450000),
    vec4(15.465782, 26.754882, 7.338986, 1.000000),
    vec4(11.029797, -4.000000, 14.389704, 0.000000),
    vec4(12.221922, 9.369338, 17.961773, 0.450000),
    vec4(9.099332, 9.369338, 17.622990, 0.450000),
    vec4(10.150820, 20.688899, 22.491317, 1.000000)
);
const uint lowBlades = 0x5ab555u;

void lawnContacts(vec3 p, inout vec2 push, inout float weight) {
    for (int i = 0; i < 16; ++i) {
        vec4 foot = grass.body[i], trail = grass.trail[i];
        if (foot.w <= 0.) break;
        addFeet(p * 100., foot * 100., vec4(trail.xyz * 100., trail.w), push, weight);
    }
    addTrailStamps(p * 100., p.xz * 100., push, weight);
}

void main() {
    gl_Position = vec4(0., 0., 2., 1.);
    if (!LAYER(2)) return;

    int copyIndex = gl_VertexIndex / 96;
    vec2 center = inPosScale.xz;
    vec3 slopeN = normalize(inNormEdge.xyz);
    float invNy = 1. / max(slopeN.y, 0.35);

    float sector = float(copyIndex) / 3.0;
    float direction = (sector + hash(center)) * 6.2831853;
    float radius = .19 + .065 * hash(center + direction);
    vec2 root = center + vec2(cos(direction), sin(direction)) * radius;

    vec2 rootRel = root - center;
    float rootY = inPosScale.y - (slopeN.x * rootRel.x + slopeN.z * rootRel.y) * invNy;
    float d = distance(vec3(root.x, rootY, root.y), grass.eye.xyz);
    vec2 seed = root * 100.;
    float fade = LAYER(9) ? smoothstep(grass.eye.w, max(grass.shape.z, grass.eye.w + .01),
                                      d + hash(seed + 17.) * 3.) : 0.;
    if (fade > .995) return;

    int vertex = gl_VertexIndex % 96;
    int bladeIdx = vertex / 4;
    int vInBlade = vertex & 3;
    bool keep = (lowBlades & (1u << bladeIdx)) != 0u;
    float lod = grass.debug.z < .5 ? 1. : smoothstep(8., 12., d);
    if (!keep && lod >= 1.) return;

    vec4 blade = tuft[vertex];
    float tip = blade.w;
    if (tip == .45) {
        // Widen surviving LOD blades smoothly across the mid/far meadow ring so the
        // continuous carpet stays lush without subpixel shimmer.
        float farWiden = keep ? .48 * smoothstep(11., 24., d) : 0.;
        vec2 halfWidth = (blade.xz - tuft[vertex ^ 3].xz) * .5;
        blade.xz += halfWidth * ((keep ? .75 : -1.) * lod + farWiden);
        blade.y *= .88;
    } else if (tip > .95) {
        vec2 axis = tuft[vertex].xz - tuft[vertex & ~3].xz;
        blade.xz += axis * .13;
    }

    Meadow m = meadow(false);
    float bladeRand = hash(seed + float(bladeIdx) * 13.37);
    float width = (.92 + .48 * hash(seed + 4.)) * grass.shape.w;
    float height = (.41 + 1.37 * mix(hash(seed + 9.), hash(seed + 8.), .25)) * (.84 + .32 * bladeRand);

    // Match the natural lush height and distribution of original short grass cards
    // (average visible short-grass species height ~0.27 m -> scale ~0.56).
    const float baseScale = 0.56;
    float instScale = inPosScale.w;
    float edgeTaper = inNormEdge.w;
    float angle = hash(seed + 22.) * 6.2831853;
    float c = cos(angle), s = sin(angle);
    mat2 rotation = mat2(c, s, -s, c);

    float reach = sqrt(clamp(baseScale, .44, 1.));
    vec2 base = tuft[vertex & ~3].xz;
    vec2 foot = root - center + rotation * base * (.014 * width);
    float rim = smoothstep(.24, .46, length(foot));
    float soilPeek = mix(.82, 1., smoothstep(.18, .65, cloud(root * .65 + vec2(4.2, 1.9))));
    blade.xz = base * 1.45 + (blade.xz - base) * reach;
    float cap = (.54 / .486) * max(1., .5 * grass.shade.w);
    height = min(cap, height * baseScale * instScale * (1.06 - .40 * rim) *
                      mix(.52, 1., smoothstep(.10, .80, edgeTaper)) * soilPeek * grass.shade.w);
    m.lowCut *= min(baseScale, 1.);

    float slopeKeep = smoothstep(.52, .80, slopeN.y);
    height *= mix(.42, 1., slopeKeep);

    // Infill tufts grow out of their own feet the same way, a little with every metre of approach (remaster_lawn.c).
    float nearScale = smoothstep(.8, 2.25, d) * min(length(inNormEdge.xyz), 1.);
    if (nearScale < 1.) {
        vec2 nearFoot = tuft[vertex & ~3].xz * 1.45;
        blade.xz = mix(nearFoot, blade.xz, nearScale);
        height *= nearScale;
    }

    vec2 flatPos = root + rotation * blade.xz * (.01 * width);
    float above = blade.y * height;
    vec2 slopeShift = slopeN.xz * (above * .01 * .32);
    vec2 flatRel = flatPos - center;
    float flatY = inPosScale.y - (slopeN.x * flatRel.x + slopeN.z * flatRel.y) * invNy;
    vec3 p = vec3(flatPos.x + slopeShift.x, flatY + above * .01, flatPos.y + slopeShift.y);

    float weight = 0., glint = 0.;
    vec2 push = vec2(0.);
    vec3 motion = vec3(0.);
    if (LAYER(8) && (tip > 0. || grass.debug.x == 5.)) lawnContacts(p, push, weight);
    if (tip > 0.) {
        motion = moveBlade(m, p.xz * 100., seed, above, tip, d * 100.,
                           grass.time.x, push, weight, glint);
        motion.xy *= mix(reach, 1., min(weight, 1.));
        if (nearScale < 1.) motion *= nearScale;
        p += motion.xzy * .01;
    }
    p.y -= max(.88, .52 * height) * fade * max(tip, .05);

    gl_Position = viewProjection * vec4(p, 1.);
#if REMASTER_FLIP_X
    gl_Position.x = -gl_Position.x;
#endif
#if REMASTER_FLIP_Y
    gl_Position.y = -gl_Position.y;
#endif
#if REMASTER_DEPTH_MINUS_ONE
    gl_Position.z = (gl_Position.z + gl_Position.w) * .5;
#endif

#if !REMASTER_DEPTH
    float farField = smoothstep(9., 23., d);
    float tint = mix(tip, .42, .18 + .33 * farField);
    colour = bladeColour(m, flatPos * 100., tint, glint * mix(.94, .55, farField));
    if (LAYER(4)) {
        float high = LAYER(5) ? standOf(seed) : .5;
        float bank = (high - .5) * mix(.20, .42, farField);
        float hue = (hash(seed + 9.) - .5) * grass.variation.z * (1. - farField);
        float green = max(0., colour.g - max(colour.r, colour.b));
        colour += green * max(hue, .5 * hue) * vec3(1.35, .12, -.18);
        colour *= 1. + bank * smoothstep(0., .45, tip);
        colour *= mix(vec3(1.), vec3(.83, .92, .98), tint);
        colour *= 1. - .075 * max(glint, 0.) * tip;
    }

    vec3 baseN = normalize(mix(vec3(0., 1., 0.), slopeN, .52));
    vec2 axis = tuft[vertex | 3].xz - tuft[vertex & ~3].xz;
    vec2 bladeDir = rotation * normalize(axis + vec2(1e-4, 0.));
    vec2 bendTilt = motion.xy / max(above, 14.0);
    float tiltGain = mix(.85, .55, farField) * smoothstep(0., 1., tip);
    vec3 bentN = normalize(baseN
        + vec3(bendTilt.x, 0., bendTilt.y) * tiltGain
        + vec3(bladeDir.x, 0., bladeDir.y) * (.14 * (1. - farField) * tip));
    bentN = normalize(vec3(bentN.x, max(bentN.y, .38), bentN.z));
    if (!LAYER(3)) {
        bentN = normalize(vec3(bladeDir.x, .35, bladeDir.y));
    }
    worldNormal = bentN;

    vec3 sunDir = grass.sun_dir.w > 0. ? normalize(grass.sun_dir.xyz) : normalize(vec3(.45, .80, .38));
    float sunPower = grass.sun_dir.w > 0. ? clamp(grass.sun_dir.w, 0., 1.) : 1.;
    vec3 viewDir = normalize(p - grass.eye.xyz);
    float backlit = pow(clamp(dot(viewDir, sunDir), 0., 1.), 3.0);
    float transStrength = grass.time.w > .5 ? clamp(grass.tall_blade.w, 0., 2.) : 1.;
    float rimWarmth = backlit * sunPower * transStrength * .58 * (1. - .65 * farField) * (1. - clamp(weight, 0., 1.));
    float edgeU = (vInBlade == 1) ? -1. : (vInBlade == 2 ? 1. : 0.);
    rimData = vec4(edgeU, tip, LAYER(4) ? rimWarmth : 0., LAYER(6) ? 67. : 65.);

    int debug = int(grass.debug.x);
    if (debug == 1) { colour = vec3(1., 0., 1.); rimData.z = 0.; }
    if (debug == 2) { colour = vec3(.36 * tip * tip); rimData.z = 0.; }
    if (debug == 3) { colour = vec3(.015 + .28 * mod(floor(p.x) + floor(p.z), 2.)); rimData.z = 0.; }
    // Mode 4 diagnostic: lime green distinguishes universal lawn from cyan original short grass & magenta hiding grass.
    if (debug == 4) { colour = vec3(.18, .95, .20); rimData.z = 0.; }
    if (debug == 5) { colour = vec3(min(weight, 1.), 0., 0.); rimData.z = 0.; }
    if (debug == 6) { colour = vec3(.09 * (1. + glint) * (1. + glint)); rimData.z = 0.; }
#endif
}
