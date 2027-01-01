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
    vec4 body[16], trail[16], variation, debug;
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
vec3 fieldColour(vec3 dark, vec3 light, vec2 p){
    if (!LAYER(1)) return mix(dark, light, .5);
    float broad = cloud(p/1250.+3.);
    float clump = cloud(p/480.);
    float fine = cloud(p/62.+7.);
    float k = mix(clump, fine, .35) + (broad-.434)*1.04;
    vec3 c = mix(dark, light, clamp(k, 0., 1.));
    // Use the difference between two scales to separate hue from brightness.
    // Warp the smaller patches so their edges do not follow the noise grid.
    vec2 warp = .5*vec2(clump, -broad) + fine*vec2(.17, -.18);
    float patchTone = cloud(p/190. + warp + 9.);
    float shift = dot(grass.variation.xy, vec2(clump-broad, patchTone-.5));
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
float standOf(vec2 root){
    vec2  p = root*.01;
    float bank = sin(dot(p, vec2(1.17,.61)) + .9*sin(p.y*1.6));
    return smoothstep(-.325, .8, bank + .55*sin(dot(p, vec2(-.72,1.83))));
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

// 5, 7, 8. MOVEMENT for one blade vertex.
//   p, root   ground position of the vertex and of its tuft
//   above     height of the vertex above the root, cm
//   tip       0 at the root, 1 at the tip
//   eyeDist   camera to tuft, cm
// Returns: x, y = sideways movement on the ground, z = up or down.
// glint = -1 to 1, the light that travels over the tips.
vec3 moveBlade(Meadow m, vec2 p, vec2 root, float above, float tip, float eyeDist,
               float time, vec2 push, float weight, out float glint){
    float stand = LAYER(5) ? standOf(root) : .6;
    float power = LAYER(7) ? clamp(m.strength, 0., 2.) : 0.;

    // Four waves. Each one bends the next, and the whole pattern travels.
    float a = radians(m.heading);
    vec2  flow = vec2(cos(a), sin(a)), side = vec2(-flow.y, flow.x);
    float k = 6.2831853/m.gustSize;
    float x = k*dot(p, flow) - grass.blade_shade.w, y = k*dot(p, side);
    float warp   = sin(.73*x+1.83*y);
    float swell  = sin(1.41*x-.91*y+1.3*warp);
    float blot   = sin(3.17*x+2.31*y+1.6*swell);
    float fringe = sin(6.83*x-4.73*y+2.1*blot);
    float gust = clamp(.5+.13*warp+.24*swell+.18*blot+.10*fringe, 0., 1.);

    // Small moving strokes break the wide gust into groups of tufts.
    float here    = dot(p, vec2(.032,.047))+stand*2.7;
    float group_  = mix(here, dot(root, vec2(.004,.006))+stand*.65, .75);
    float stagger = sin(dot(root, vec2(.081,-.067))+2.3*stand);
    float ripple  = sin(group_+x*5.27+y*3.1+blot+.55*stagger);
    float flick   = sin(time*10.7+here+fringe)+.42*sin(time*21.1-here*1.7+blot);
    float tips    = tip*tip*flick*(.65+.35*gust);
    float curl    = sin(10.3*x+8.9*y+1.22*fringe);
    float strokes = sin(17.7*x-14.1*y+1.5*curl+.45*here);
    float flank   = sin(14.9*x+19.3*y+blot+1.3*strokes+.63*here);
    float breath  = smoothstep(-.8, .7, swell+.68*blot+.49*sin(group_+fringe));
    float tufts   = (.38*curl+.37*strokes+.25*flank)*(.45+.80*breath);
    float surge   = smoothstep(.13, .87, gust+.10*ripple+.23*tufts);
    float bend    = 5.+(7.8+.7*stagger)*surge+tips*(.55+.65*gust);
    vec2  drift   = power*(flow*max(0., bend)+side*3.*(.72*ripple+.22*tips));

    float flatten = clamp(weight, 0., 1.);
    vec2  lean = drift*(1.-flatten)+push*m.press/max(1., weight);
    float sink = 0.;

    // Neighbouring tufts rest in the same direction. Some areas stay short.
    if (LAYER(5)) {
        vec2  g = root*.007;
        float turn  = sin(g.x+.73*g.y);
        float cross_ = sin(g.y*1.38-g.x*.47+turn);
        vec2  rest  = vec2(cross_, turn)*4.1;
        sink = (1.-stand)*m.lowCut+smoothstep(.45, 1.65, turn+cross_)*m.lowCut*.85;
        lean += rest*(1.-flatten);
        vec2  r = root*.0038;
        float area = sin(r.x+1.3*cross_)+sin(r.y*1.43+turn);
        float cut  = smoothstep(-.25, 1.45, area-.6*stand)*clamp(m.lowCut/18., 0., 1.);
        lean *= 1.-.56*cut;
        vec2  q = g*2.35+vec2(cross_, turn)*1.6;
        float fans = sin(q.x+sin(q.y))*cos(q.y-.7*turn);
        float arc  = 3.7*fans+2.1*cross_+1.7*turn+1.2*stand;
        float low  = smoothstep(.14, .87, fans+.18*stand)*clamp(m.lowCut/16., 0., 1.);
        sink += max(above, 0.)*(.36*cut+.34*low*(1.-cut));
        lean += (1.-flatten)*(1.-cut)*.75*((9.-5.*low)*vec2(cos(arc), sin(arc))-rest);
    }

    // 7. Light on the tips comes from the same wave as the bend.
    float distant = smoothstep(500., 1150., eyeDist);
    glint = clamp(.44*(2.*surge-1.)+1.79*tufts, -1., 1.);
    glint = mix(.62*glint+.26*sin(10.3*x+8.9*y+1.22*fringe+1.25*stagger), glint, distant);
    float marks = smoothstep(.30, .78, surge+.18*curl+.09*strokes);
    glint += .58*smoothstep(.30, .85, tip)*distant*(.35+.65*stand)*(2.*marks-1.);
    // At play distance, resolve the wider light travelling with the gust
    // instead of picking out every individual stroke on a subpixel blade.
    float sweep = clamp(.64*swell+.42*warp+.29*blot, -1., 1.);
    glint = mix(clamp(glint, -1., 1.), sweep, .18+.58*smoothstep(700., 2100., eyeDist));
    glint *= tip*min(power, 1.)*(1.-flatten);

    // Never let the resting direction point against the wind.
    lean += flow*max(0., min(2.*power, dot(drift, flow))-dot(lean, flow))
          * min(power, 1.)*(1.-smoothstep(0., .15, flatten));
    return vec3(lean, -.014*dot(lean, lean)-flatten*13.-sink)*tip*(.35+.65*tip);
}

// 4. BLADE COLOUR. Same field as the ground, cool at the root, warm at the tip.
vec3 bladeColour(Meadow m, vec2 p, float tip, float glint){
    if (!LAYER(4)) return fieldColour(m.shade, m.sunny, p)*.79;
    vec3 c = fieldColour(m.bladeShade, m.sunny, p)*.79*mix(.68, 1.30, tip);
    c *= mix(vec3(.76,.88,.89), vec3(1.48,1.18,.79), tip*tip);
    return c*(1.+glint*vec3(.94,.73,.20));
}

// 3, 6. LIGHT. Blades and ground use the SAME light: straight up, never per blade.
// shadow = 1 in the sun, 0 in the shade of a tree or a character.
vec3 meadowLight(vec3 colour, vec3 sunLight, vec3 skyLight, float shadow){
    return colour*(sunLight*shadow+skyLight);
}

Meadow meadow(bool tall) {
    return Meadow(tall ? grass.tall_shade.rgb : grass.shade.rgb,
                  tall ? grass.tall_sunny.rgb : grass.sunny.rgb,
                  tall ? grass.tall_blade.rgb : grass.blade_shade.rgb,
                  grass.wind.x, grass.wind.y, grass.wind.z, max(1., grass.wind.w),
                  grass.shape.x, grass.shape.y);
}
