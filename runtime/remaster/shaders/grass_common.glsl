// std140 layout of RemasterGrass. World positions and radii here are metres.
#ifdef UNDERGROWTH
layout(std140, set = 0, binding = 27)
#elif REMASTER_VERTEX
layout(std140, set = 0, binding = 24)
#else
layout(std140, set = 1, binding = 24)
#endif
uniform RemasterGrass {
    vec4 time, eye, wind, shape;
    vec4 shade, sunny, blade_shade;
    vec4 tall_shade, tall_sunny, tall_blade;
    vec4 body[16], trail[16];
    vec4 sun_dir;
    vec4 trail_pos[16], trail_dir[16];
    vec4 variation, debug, weather;
} grass;

#define LAYER(n) ((int(grass.debug.y) & (1 << (n))) != 0)

// ---------- RealTimePokeTFT grass: the portable core ----------
// All distances are CENTIMETRES. If your game uses metres, pass position * 100
// and divide the returned movement by 100. Colours are linear.
// ground positions are vec2 (the two flat axes), height is separate.

struct Meadow {
    vec3  shade;      // darkest ground colour of the area
    vec3  sunny;      // brightest ground colour of the area
    vec3  bladeShade; // like shade, but a little lighter. Only for blades
    float heading;    // wind direction in degrees                   15
    float strength;   // 0 to 2                                       1
    float speed;      // how fast gusts travel, cm per second       104
    float gustSize;   // cm                                         850
    float lowCut;     // how much shorter the low groups are, cm     12
    float press;      // how far feet push the blades, cm            25
};

float hash(vec2 i){
    vec3 q = fract(i.xyx*.1031);
    q += dot(q, q.yzx+33.33);
    return fract((q.x+q.y)*q.z);
}
// Soft cloudy noise from 0 to 1. A tiling noise texture works too.
float cloud(vec2 p){
    vec2 i = floor(p), f = fract(p);
    f = f*f*(3.-2.*f);
    return mix(mix(hash(i),              hash(i+vec2(1.,0.)), f.x),
               mix(hash(i+vec2(0.,1.)), hash(i+vec2(1.,1.)), f.x), f.y);
}

// 1. GROUND COLOUR. The ground AND the blades call this with the same position.
// Multi-octave rotated domain-warped variation prevents mid/far grid or stripe tiling.
vec3 fieldColour(vec3 dark, vec3 light, vec2 p){
    if (!LAYER(1)) return mix(dark, light, .5);
    const mat2 rotA = mat2(.80, -.60, .60, .80);
    const mat2 rotB = mat2(.60, .80, -.80, .60);
    vec2 macroWarp = vec2(cloud(p/3200. + vec2(1.7, 4.3)),
                          cloud((rotA * p)/2700. + vec2(8.1, 2.9))) - .5;
    vec2 wp = p + macroWarp * 520.;
    float macro = cloud((rotB * p)/2400. + macroWarp * .65 + vec2(5.2, 1.4));
    float broad = cloud(wp/1250. + 3.);
    float clump = cloud((rotA * wp)/480. + vec2(2.1, -3.4));
    float fine  = cloud((rotB * p)/62. + 7.);
    float k = mix(clump, fine, .35) + (broad - .434) * .88 + (macro - .5) * .36;
    vec3 c = mix(dark, light, clamp(k, 0., 1.));
    // Use the difference between scales to separate hue from brightness.
    // Domain-warp the smaller patches so their edges never follow a noise grid.
    vec2 warp = .52*vec2(clump, -broad) + fine*vec2(.17, -.18) + macroWarp*.45;
    float patchTone = cloud((rotA * wp)/190. + warp + 9.);
    float shift = dot(grass.variation.xy, vec2(mix(clump - broad, macro - .5, .32), patchTone - .5));
    // Trade red for green at nearly constant luminance. Keep frost and soil.
    float green = clamp((light.g-max(light.r,light.b))*32., 0., 1.);
    // Leave the warm end intact. Keep the cooler end close to its own
    // palette and soften its saturation, especially in the dry presets.
    float cool = clamp(-shift * 2.5, 0., 1.) * green;
    float tint = clamp(max(shift, .48*shift), -.23, .48)*green*max(0., c.g-c.b);
    c = max(vec3(0.), c + tint*vec3(1.,-.29,.16));
    return mix(c, vec3(dot(c, vec3(.2126,.7152,.0722))), .11*cool);
}
// leafTile = the grey ground picture, repeated every 400 cm.
vec3 groundColour(Meadow m, vec2 p, float leafTile){
    vec3 c = fieldColour(m.shade, m.sunny, p)*.79;
    return LAYER(1) ? c*leafTile*2.17 : c;
}

// 5. GROUPS. 0 = low cool group, 1 = tall warm group. One value for a whole tuft.
// Domain-warped non-orthogonal fields prevent repeating clump rows across hills.
float standOf(vec2 root){
    vec2 p = root * .01;
    vec2 w = vec2(cloud(p * .085 + vec2(3.1, 1.7)),
                  cloud(p * .085 + vec2(7.9, 5.3))) - .5;
    vec2 q = p + w * 2.6;
    float bank = sin(dot(q, vec2(1.13, .67)) + .85 * sin(dot(q, vec2(-.41, 1.54))));
    float pocket = cloud(q * .23 + vec2(11.3, 4.7));
    return smoothstep(-.30, .82, bank * .62 + .48 * sin(dot(q, vec2(-.79, 1.77))) + (pocket - .5) * .65);
}

// 8. FEET. body = feet position (ground x, height, ground y) and radius.
// trail = where the feet were a moment ago, and pressure from 0 to 1.
// Call it once for every character near the grass.
void addFeet(vec3 p, vec4 body, vec4 trail, inout vec2 push, inout float weight){
    vec3  d = p-body.xyz, axis = trail.xyz-body.xyz;
    float a2 = dot(axis.xz, axis.xz);
    float t  = clamp(dot(d.xz, axis.xz)/(a2+100.), 0., 1.);
    d -= axis*t;
    float r2 = dot(d.xz, d.xz);
    float f  = clamp(1.-(r2*.3086+d.y*d.y*.203)/max(1., body.w*body.w), 0., 1.);
    f *= f*trail.w*mix(1., .8, t*smoothstep(0., 900., a2));
    push   += d.xz/sqrt(r2+36.)*f;
    weight += f;
}

// Persistent staggered-rebound footprint trail ring buffer (all inputs in cm).
// Blades bend along the character's travel + parting direction and rebound with
// per-clump/per-blade staggered recovery timing while ambient wind continues.
void addTrailStamps(vec3 pCm, vec2 seedCm, inout vec2 push, inout float weight){
    float now = grass.time.x;
    if (now <= 0.) return;
    float clumpJitter = hash(floor(seedCm * .025) + vec2(3.1, 7.7));
    float bladeJitter = hash(floor(pCm.xz * .18) + vec2(13.7, 5.9));
    float stagger = .62 + .68 * clumpJitter + .24 * bladeJitter;
    for (int i = 0; i < 16; ++i) {
        vec4 tp = grass.trail_pos[i];
        if (tp.w <= 0.) continue;
        float age = now - tp.w;
        if (age < 0.) continue;
        vec4 td = grass.trail_dir[i];
        float life = max(.25, td.w * stagger);
        if (age >= life) continue;
        vec3 d = pCm - tp.xyz * 100.;
        float rad = max(40., td.y * 100.);
        float r2 = dot(d.xz, d.xz);
        float f = clamp(1. - (r2 * .34 + d.y * d.y * .22) / (rad * rad), 0., 1.);
        if (f <= 0.) continue;
        float u = age / life;
        // Brief hold after footstep, then smooth staggered elastic rebound.
        float rebound = (1. - u) * (1. - u) * (1. + 1.15 * u);
        float w = f * f * rebound;
        vec2 radial = d.xz / sqrt(r2 + 49.);
        vec2 dir = normalize(radial * .65 + td.xz * .75 + vec2(1e-5, 0.));
        push += dir * w;
        weight += w;
    }
}

// 5, 7, 8. MOVEMENT for one blade vertex.
//   p, root   ground position of the vertex and of its tuft
//   above     height of the vertex above the root, cm
//   tip       0 at the root, 1 at the tip
//   eyeDist   camera to tuft, cm
// Returns: x, y = sideways movement on the ground, z = up or down.
// glint = -1 to 1, the light that travels over the tips.
vec3 moveBlade(Meadow m, vec2 p, vec2 root, float above, float tip, float eyeDist,
               float time, vec2 push, float weight, out float glint){
    glint = 0.;
    if (tip <= 0.) return vec3(0.);
    float stand = LAYER(5) ? standOf(root) : .6;
    float bendScale = grass.time.w > .5 ? clamp(grass.tall_sunny.w, 0., 3.) : 1.;
    float power = LAYER(7) ? clamp(m.strength, 0., 2.) * bendScale : 0.;

    // Directional traveling gust fronts along wind heading with calm lulls.
    float a = radians(m.heading);
    vec2  flow = vec2(cos(a), sin(a)), side = vec2(-flow.y, flow.x);
    float k = 6.2831853/m.gustSize;
    // Coherent clump-level phase (root) + tiny local continuity offset (p - root).
    vec2  wavePos = mix(root, p, .18);
    float x = k*dot(wavePos, flow) - grass.blade_shade.w, y = k*dot(wavePos, side);
    // Per-clump rebound stagger so clumps recover in staggered phases after a gust passes.
    float stagger = sin(dot(root, vec2(.081, -.067)) + 2.3 * stand);
    float xs = x - .28 * stagger;
    float warp   = sin(.73*xs + 1.83*y);
    float swell  = sin(1.41*xs - .91*y + 1.25*warp);
    float blot   = sin(3.17*xs + 2.31*y + 1.45*swell);
    float fringe = sin(6.83*xs - 4.73*y + 1.85*blot);
    float gust = clamp(.5 + .14*warp + .26*swell + .17*blot + .09*fringe, 0., 1.);

    // Brief calm lulls between passing gust fronts (eliminates perpetual shaking).
    float lullWave = .5 + .5 * sin(.41 * x + .29 * y + .85 * warp);
    float lull = smoothstep(.14, .74, lullWave);

    // Coherent clump-level ripple + subtle per-blade tip flutter (attenuated at distance & in lulls).
    float here    = dot(p, vec2(.032, .047)) + stand * 2.7;
    float group_  = mix(here, dot(root, vec2(.004, .006)) + stand * .65, .78);
    float ripple  = sin(group_ + xs * 4.8 + y * 2.9 + blot + .45 * stagger);
    float nearFlutter = 1. - smoothstep(600., 1450., eyeDist);
    float flick   = (time > 0.)
        // (7.8 and 14.3 rad/s as whole turns per 8192 s, where the clock starts over)
        ? (sin(time * (10170.*6.2831853/8192.) + here + fringe) + .35 * sin(time * (18645.*6.2831853/8192.) - here * 1.5 + blot)) * nearFlutter
        : 0.;
    float curl    = sin(10.3*xs + 8.9*y + 1.15*fringe);
    float strokes = sin(17.7*xs - 14.1*y + 1.35*curl + .45*here);
    float flank   = sin(14.9*xs + 19.3*y + blot + 1.15*strokes + .63*here);
    float breath  = smoothstep(-.75, .72, swell + .62*blot + .45*sin(group_ + fringe));
    float tufts   = (.38*curl + .37*strokes + .25*flank) * (.35 + .75*breath);
    float surge   = smoothstep(.15, .86, gust + .09*ripple + .18*tufts) * mix(.18, 1., lull);
    float tips    = tip * tip * flick * (.22 + .78 * surge);

    // Upwind gust pushes strongly along flow; calm lull keeps gentle resting poise.
    float bend    = 1.8 * lull + (11.5 + 1.4 * stagger) * surge + tips * (.45 + .65 * surge);
    vec2  drift   = power * (flow * max(0., bend) + side * 2.4 * (.62 * ripple * mix(.25, 1., lull) + .24 * tips));

    float flatten = clamp(weight, 0., 1.);
    vec2  lean = drift * (1. - flatten) + push * m.press / max(1., weight);
    float sink = 0.;

    // Neighbouring tufts rest in the same direction. Some areas stay short.
    if (LAYER(5)) {
        vec2  g = root * .007;
        float turn  = sin(g.x + .73 * g.y);
        float cross_ = sin(g.y * 1.38 - g.x * .47 + turn);
        vec2  rest  = vec2(cross_, turn) * 3.8;
        sink = (1. - stand) * m.lowCut + smoothstep(.45, 1.65, turn + cross_) * m.lowCut * .85;
        lean += rest * (1. - flatten);
        vec2  r = root * .0038;
        float area = sin(r.x + 1.3 * cross_) + sin(r.y * 1.43 + turn);
        float cut  = smoothstep(-.25, 1.45, area - .6 * stand) * clamp(m.lowCut / 18., 0., 1.);
        lean *= 1. - .52 * cut;
        vec2  q = g * 2.35 + vec2(cross_, turn) * 1.6;
        float fans = sin(q.x + sin(q.y)) * cos(q.y - .7 * turn);
        float arc  = 3.7 * fans + 2.1 * cross_ + 1.7 * turn + 1.2 * stand;
        float low  = smoothstep(.14, .87, fans + .18 * stand) * clamp(m.lowCut / 16., 0., 1.);
        sink += max(above, 0.) * (.34 * cut + .32 * low * (1. - cut));
        lean += (1. - flatten) * (1. - cut) * .70 * ((8.5 - 4.5 * low) * vec2(cos(arc), sin(arc)) - rest);
    }

    // 7. Light on the tips comes from the same traveling wave as the bend.
    float distant = smoothstep(500., 1150., eyeDist);
    glint = clamp(.52 * (2. * surge - 1.) + 1.35 * tufts * lull, -1., 1.);
    glint = mix(.64 * glint + .24 * sin(10.3*xs + 8.9*y + 1.15*fringe + 1.2*stagger) * lull, glint, distant);
    float marks = smoothstep(.28, .78, surge + .16 * curl + .08 * strokes);
    glint += .48 * smoothstep(.30, .85, tip) * distant * (.35 + .65 * stand) * (2. * marks - 1.);
    float sweep = clamp((.64 * swell + .42 * warp + .29 * blot) * mix(.35, 1., lull), -1., 1.);
    glint = mix(clamp(glint, -1., 1.), sweep, .20 + .62 * smoothstep(700., 2100., eyeDist));
    glint *= tip * min(power, 1.) * (1. - flatten);

    // Never let the resting direction point against the wind.
    lean += flow * max(0., min(2. * power, dot(drift, flow)) - dot(lean, flow))
          * min(power, 1.) * (1. - smoothstep(0., .15, flatten));

    // Arc-length preserving non-linear cantilever bend (root pinned at y = 0).
    float flex = tip * (.28 + .72 * tip);
    vec2  horiz = lean * flex;
    float L = max(above, 8.0);
    float hLen = length(horiz);
    float theta = clamp(hLen / L, 0., 1.36);
    vec2  dxz = (hLen > 1e-4) ? (horiz / hLen) * (L * sin(theta)) : vec2(0.);
    float dy  = L * (cos(theta) - 1.) - flatten * min(above * .55, 13.) * flex - sink * flex;
    return vec3(dxz, dy);
}

// 4. BLADE COLOUR. Same field as the ground, darker root AO, warmer brighter tips.
vec3 bladeColour(Meadow m, vec2 p, float tip, float glint){
    if (!LAYER(4)) return fieldColour(m.shade, m.sunny, p)*.79;
    float rootAO = mix(.58, 1.32, smoothstep(0., 1., tip));
    vec3 c = fieldColour(m.bladeShade, m.sunny, p)*.79*rootAO;
    c *= mix(vec3(.74,.87,.90), vec3(1.44,1.17,.80), tip*tip);
    // Keep albedo glint restrained so bent-blade G-buffer normals and deferred
    // shadows drive the primary sunlit wave crests without glowing in shade.
    return c*(1.+glint*vec3(.42,.33,.10));
}

// 3, 6. LIGHT. Direct sun + cool sky ambient fill.
// shadow = 1 in the sun, 0 in the shade of a tree or a character.
vec3 meadowLight(vec3 colour, vec3 sunLight, vec3 skyLight, float shadow){
    return colour*(sunLight*shadow+skyLight);
}

// Full grass shading model with shadow-suppressed warm backlit edge translucency
// and cool sky-light ambient fill preserved in shadow.
vec3 meadowShade(vec3 colour, vec3 sunLight, vec3 skyLight, float shadow,
                 float backlitEdge, float translucency){
    vec3 direct = sunLight * shadow;
    vec3 rim = colour * vec3(1.18, .94, .28) * max(0., backlitEdge) * clamp(translucency, 0., 2.) * shadow;
    return colour * (direct + skyLight) + rim * sunLight;
}

Meadow meadow(bool tall) {
    return Meadow(tall ? grass.tall_shade.rgb : grass.shade.rgb,
                  tall ? grass.tall_sunny.rgb : grass.sunny.rgb,
                  tall ? grass.tall_blade.rgb : grass.blade_shade.rgb,
                  grass.wind.x, grass.wind.y, grass.wind.z, max(1., grass.wind.w),
                  grass.shape.x, grass.shape.y);
}

// Weather-reactive grass blades: subtle rain darkening & progressive snow-tip frosting.
// Branched out at zero extra ALU cost when clear (rain_wetness == 0 && snow_dust == 0).
void applyGrassWeather(inout vec3 alb, vec3 n, float tip, inout float rimWarmth) {
    float rainWet = clamp(grass.weather.x, 0., 1.);
    float snowDust = clamp(grass.weather.z, 0., 1.);
    float storm = clamp(grass.weather.w, 0., 1.);
    if (rainWet <= .005 && snowDust <= .005) return;
    if (rainWet > .005) {
        // Subtly deepen wet grass albedo and soften backlit glare under overcast rain/storms.
        float wetFactor = rainWet * (.52 + .28 * storm) * mix(1., .82, tip);
        alb *= mix(vec3(1.), vec3(.74, .79, .84), wetFactor);
        rimWarmth *= 1. - .55 * storm * rainWet;
    }
    if (snowDust > .005) {
        // Progressive painterly snow frosting on upper grass blade tips.
        float tipBand = smoothstep(.24, .88, tip);
        float upBias = smoothstep(.35, .90, n.y);
        float frost = clamp(tipBand * (.68 + .32 * upBias) * snowDust * (.76 + .24 * storm), 0., .90);
        vec3 snowCol = mix(vec3(.68, .75, .85), vec3(.80, .85, .92), tipBand);
        alb = mix(alb, snowCol, frost);
        rimWarmth *= 1. - frost * .75;
    }
}
