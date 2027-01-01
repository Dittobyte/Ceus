#if REMASTER_VERTEX
layout(std140,set=0,binding=24)
#else
layout(std140,set=1,binding=24)
#endif
uniform Vegetation {
    vec4 time,eye,body,sunDir,sun,sky,fog,wind,debug;
    vec4 deep[8],middle[8],bright[8],wood[8],look[32];
} veg;
#define LAYER(n) ((int(veg.debug.y)&(1<<(n)))!=0)
#define SUN veg.sunDir.xyz
// Leaf cards of the trees grown from seeds: the right column of the atlas, and the needle cells in
// its bottom row. The cell at the bottom left holds the falling leaves.
bool seededCard(vec2 uv){return uv.x>=1.||(uv.y>=1.&&uv.x>=1./3.);}
vec3 treeNormal(vec3 n,int role){
    if(role!=2)return n;
    // Use the spray orientation for form. Thin-leaf transmission is
    // a pigment term rather than a normal pointing at the sun.
    return normalize(n+vec3(0.,.38,0.));
}
float canopyPool(vec3 p){
    vec2 q=(p.xz-p.y*SUN.xz/max(.32,SUN.y))*.0122718;
    vec2 a=vec2(12.,23.),b=vec2(189.,82.);
    float patch_=sin(dot(q,b))*.13+sin(dot(q,vec2(-b.y,b.x)))*.09;
    float fold=sin(dot(q,vec2(-a.y,a.x))+.76);
    return smoothstep(-.63,.36,cos(dot(q,a)+fold*.82)+.52*fold+patch_);
}
float hash(vec2 i){
    vec3 q = fract(i.xyx*.1031);
    q += dot(q, q.yzx+33.33);
    return fract((q.x+q.y)*q.z);
}
float cloud(vec2 p){
    vec2 i = floor(p), f = fract(p);
    f = f*f*(3.-2.*f);
    return mix(mix(hash(i),              hash(i+vec2(1.,0.)), f.x),
               mix(hash(i+vec2(0.,1.)), hash(i+vec2(1.,1.)), f.x), f.y);
}

// 3. COLOUR OF ONE SPRAY. Work it out once per spray, not per pixel.
//   out_    direction the spray points, away from the crown (length 1)
//   clump   random 0 to 1, the SAME for all sprays inside one 2 m cube
//   own     random 0 to 1 for this spray
vec3 sprayColour(vec3 deep, vec3 middle, vec3 bright, vec3 out_, float clump, float own){
    float l = .47+.33*out_.y+.24*(clump-.5)+.16*(own-.5);
    return l<.5 ? mix(deep, middle, max(0., l*2.)) : mix(middle, bright, min(1., l*2.-1.));
}
vec3 barkPaint(vec3 wood, float around, float height, float pale){
    // Offset identifies wood with a continuous flare. The same luminance
    // field supplies the relief, so the raised lip follows each painted split.
    // Birch curls, smooth lenticels and dry checks use the same pigment
    // as the height field. Wood U selects the treatment independently of hue.
    if(around>=48.){
        float u=mod(around,8.);
        float base=cloud(vec2(u*4.1,height*1.62));
        float grain=cloud(vec2(u*19.,height*3.2)+.74*base);
        if(around<64.){
            float curl=cloud(vec2(u*6.,height*29.+base*1.7));
            float mark=smoothstep(.62,.83,curl)*smoothstep(.31,.66,base);
            float veil=.99+.16*(base-.5)+.11*(grain-.5);
            if(around<56.){
                // Dark, short horizontal lenticels alternate with larger
                // scars on the peeling, high-albedo birch surface.
                float scar=cloud(vec2(u*4.8+2.7,height*12.+base*1.7));
                float fissure=smoothstep(.73,.85,scar)*smoothstep(.41,.72,grain);
                float dash=smoothstep(.70,.86,curl)*smoothstep(.35,.59,base);
                float value=(veil+.09*(curl-.5))*(1.-.83*max(fissure,dash));
                return wood*max(.067,value);
            }
            return wood*(veil-.23*mark+.06*(grain-.5));
        }
        float split=cloud(vec2(u*33.+grain*1.1,height*3.6)+base);
        float dry=smoothstep(.55,.86,split)*smoothstep(.27,.62,grain);
        float cut=around>=72.?smoothstep(.63,.88,cloud(vec2(11.*u,16.*height)+grain)):0.;
        // Wide, irregular plates remain visible after the fine splits
        // have fallen below a pixel. Bias the raised side of each crack.
        float rib=cloud(vec2(8.*u+base,1.7*height)+.72*grain);
        float rim=smoothstep(.37,.62,split)*(1.-smoothstep(.62,.81,split));
        float mottling=cloud(vec2(17.*u,11.*height)+grain);
        float contrast=1.06+.57*(rib-.5)+.32*(base-.5)+.59*(mottling-.5)
                       +.26*(grain-.5)+.16*rim-.69*dry-.25*cut;
        return wood*clamp(contrast,.18,1.76);
    }
    if(around>=32.){
        float u=around-32.;
        float field=cloud(vec2(u*3.6,height*.92));
        float drift=cloud(vec2(u*8.,height*3.4)+field);
        float x=u*15.+1.6*(field-.5)+.81*(drift-.5);
        float band=floor(x);
        float seed=hash(vec2(band,9.));
        float y=height*(.97+1.76*seed)+3.*seed;
        float plate=hash(vec2(band,floor(y)));
        float t=fract(y);
        float fade=smoothstep(.0,.21,t)*(1.-smoothstep(.61,1.,t));
        float strength=fade*smoothstep(.14,.52,plate);
        float centre=.21+.55*plate+.09*(drift-.5);
        float w=.033+.098*strength;
        float s=fract(x)-centre;
        float split=1.-smoothstep(.0,w+.038,abs(s));
        float lip=1.-smoothstep(.0,.13,abs(s-w-.025));
        float tone=.986+.21*(field-.5)+.12*(drift-.5)
                   +strength*(.13*(plate-.5)-.38*split+.12*lip);
        return wood*tone;
    }
    float broad  = cloud(vec2(around, height)*2.);
    float streak = cloud(vec2(5.*around-3.*height, 3.*around+5.*height)+.45*broad);
    float x     = around*9.4+1.5*(cloud(vec2(around*3., height*1.4))-.5);
    float plate = abs(fract(x)-.5)*2.;
    float hue   = hash(vec2(floor(x), floor(height*1.2+hash(vec2(floor(x), 3.))*3.)));
    float gap   = smoothstep(.70, .93, plate)*(.35+.65*streak);
    vec3 brown = wood*(.80+.42*hue)*(1.-.62*gap)*(1.+.18*(1.-plate));
    float dash = smoothstep(.66, .74, cloud(vec2(around*2.6+7., height*15.)))*smoothstep(.35, .62, broad);
    vec3 birch = mix(wood*(.86+.20*streak)*(1.-.10*gap), vec3(.10,.07,.09), .86*dash);
    return mix(brown, birch, pale)*mix(vec3(.46,.50,.44), vec3(1.), smoothstep(-.02, .5, height));
}

// Distance along the unobstructed camera segment, with a smooth chest end.
float opening(vec3 p, float ragged) {
    if (!LAYER(9) || veg.body.w < .5) return 1.;
    vec3 d=p-veg.eye.xyz, ray=veg.body.xyz-veg.eye.xyz;
    float t=dot(d,ray)/max(.0001,dot(ray,ray));
    float radius=length(d-ray*clamp(t,0.,1.))-veg.look[31].z;
    vec4 edge=veg.look[8];
    float side=smoothstep(edge.x,edge.y,radius-ragged);
    return max(side,smoothstep(.96,1.02,t))*smoothstep(edge.z,edge.w,length(d)-ragged);
}

// Same metre-to-centimetre conversion and noise field as grass_common.glsl.
float fieldPool(vec2 p) {
    vec2 cm=p*100.;
    float broad=cloud(cm/1250.+3.);
    return clamp(mix(cloud(cm/480.),cloud(cm/62.+7.),.35)+(broad-.434)*1.04,0.,1.);
}
float treeGust(vec2 p,vec2 flow) {
    float k=628.31853/max(1.,veg.look[30].w);
    float x=k*dot(p,flow)-veg.look[31].x,y=k*dot(p,vec2(-flow.y,flow.x));
    float warp=sin(.73*x+1.83*y);
    float swell=sin(1.41*x-.91*y+1.3*warp);
    float blot=sin(3.17*x+2.31*y+1.6*swell);
    float fringe=sin(6.83*x-4.73*y+2.1*blot);
    return clamp(.5+.13*warp+.24*swell+.18*blot+.10*fringe,0.,1.);
}
