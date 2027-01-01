#version 460
#include "tree_common.glsl"
layout(std140,set=0,binding=4) uniform View { mat4 viewProjection; };
layout(location=0) in vec3 localPos;
layout(location=1) in vec3 localRoot;
layout(location=2) in vec4 card;
layout(location=3) in vec3 outward;
layout(location=4) in vec3 randomRole;
layout(location=5) in mat4 world;
layout(location=0) out vec4 positionRole;
layout(location=1) out vec4 normalKind;
layout(location=2) out vec4 uvTipPool;
layout(location=3) out vec4 paint;
layout(location=4) flat out vec4 blendData;
invariant gl_Position;
precise gl_Position;
void main(){
    mat3 basis=mat3(world);
    vec3 origin=world[3].xyz;
    vec3 p=basis*localPos+origin;
    vec3 root=basis*localRoot+origin;
    int role=int(randomRole.z+.5), kind=clamp(int(card.w+.5),0,7);
    vec3 n=normalize(basis*outward);
    vec3 colour=role==0?veg.wood[kind].rgb:veg.middle[kind].rgb;
    float tip=card.z;
    if(role==2){
#if REMASTER_PASS == 1
        // A stable subset of complete oak sprays leaves light gaps. All
        // vertices of one spray have the same baked random value.
        int palette=int(world[1].w);
        float skip=kind==1 ? veg.look[13].w : 0.;
        if(palette==6 || palette==7) skip=veg.look[14].x;
        else if(kind==2 && palette==0) skip=veg.look[14].y;
        else if(palette==4) skip=veg.look[14].z;
        else if(palette==5) skip=veg.look[14].w;
        if(seededCard(card.xy)) p-=basis*outward*clamp(floor(randomRole.y)*.01,0.,1.1);
        float shadowSeed=seededCard(card.xy)?fract(randomRole.y):randomRole.y;
        if(world[2].w>=1. ? shadowSeed>world[2].w-1. : shadowSeed<skip){
            gl_Position=vec4(0.,0.,2.,1.);
            return;
        }
        float size=1.; // Camera clearance must not move cast shadows.
#else
        float size=opening(root,0.);
        p=root+(p-root)*size;
#endif
#ifndef UNDERGROWTH
        if(LAYER(7)){
            vec2 flow=vec2(cos(veg.wind.w),sin(veg.wind.w));
            float ripple=sin(dot(p,vec3(1.25,.70,.64))-veg.wind.y);
            float gust=veg.look[30].w>0.?2.*treeGust(root.xz,flow)-1.:sin(dot(p.xz,vec2(.55,-.63))-veg.wind.z);
            float wave=(.36+.42*ripple+.38*gust)*veg.wind.x*tip*veg.look[9].z*size;
            if(world[2].w>0.) wave*=1.4;
            p+=vec3(flow.x,-.35,flow.y)*wave;
        }
#endif
#if REMASTER_PASS == 0
        // Continuous clumps across all three axes, independent of LOD and view.
        vec3 q=root/veg.look[9].w;
        float group=cloud(q.xz+q.y*vec2(.47,-.63)+.38*cloud(q.xy));
        colour=LAYER(3)?sprayColour(veg.deep[kind].rgb,colour,veg.bright[kind].rgb,n,group,seededCard(card.xy)?.5+.06*(fract(randomRole.y)-.5):randomRole.y):colour*.8;
        if(seededCard(card.xy)) colour*=randomRole.x;
        vec3 warm=veg.look[1].rgb;
        float sunEdge=LAYER(6)?veg.sunDir.w*clamp(veg.sun.w,0.,1.)*(1.-veg.eye.w):0.;
        warm+=veg.look[2].rgb*clamp(.42+.72*dot(n,SUN),0.,1.)*sunEdge;
        colour*=mix(veg.look[0].rgb,warm,LAYER(4)?veg.look[0].w+veg.look[1].w*tip:.72);
        float halo=smoothstep(.76,.99,dot(normalize(p-veg.eye.xyz),SUN));
        colour*=1.+veg.look[3].rgb*tip*halo*sunEdge;
#endif
    }
#ifdef UNDERGROWTH
    float above=max(0.,p.y-origin.y);
    float bend=smoothstep(.0,.55,above);
    float weight=0., glint=0.;
    vec2 push=vec2(0.);
    if((int(grass.debug.y)&256)!=0 && bend>0.) contacts(p,push,weight);
    Meadow m=meadow(false);
    m.lowCut=0.;
    vec3 motion=moveBlade(m,p.xz*100.,origin.xz*100.,above*100.,bend,
                          distance(origin,grass.eye.xyz)*100.,grass.time.x,push,weight,glint);
    p+=motion.xzy*.01;
    if(role==2){
        float exposed=smoothstep(.06,.63,above);
        // Bracken and dock have a negative marker. Light their folded
        // bases relative to the slope, avoiding a dark horizontal band.
        float shade=mix(.48,1.35,exposed);
        if(randomRole.x==.5){
            // Sedge blades emerge from the same soft green base.
            float h=localPos.y*world[1].y;
            shade=mix(.92,1.35,smoothstep(-.03,.52,h));
            n=normalize(mix(vec3(0.,1.,0.),n,.19+.54*smoothstep(.04,.62,h)));
            float value=dot(colour,vec3(.27,.64,.09));
            colour*=mix(clamp(.23/max(.055,value),.88,2.),1.,smoothstep(.08,.53,h));
        }
        if(randomRole.x<0.){
            float h=localPos.y*world[1].y;
            shade=mix(.93,1.35,smoothstep(.015,.63,h));
        }
        colour*=shade*(1.+.18*glint);
    }
#endif
    gl_Position=viewProjection*vec4(p,1.);
#if REMASTER_FLIP_X
    gl_Position.x=-gl_Position.x;
#endif
#if REMASTER_FLIP_Y
    gl_Position.y=-gl_Position.y;
#endif
#if REMASTER_DEPTH_MINUS_ONE
    gl_Position.z=(gl_Position.z+gl_Position.w)*.5;
#endif
    positionRole=vec4(p,float(role));
    normalKind=vec4(n,float(kind));
#if REMASTER_PASS == 0
    float u=smoothstep(.15,2.,p.y-origin.y)*veg.sunDir.w;
    float pool=u>=1.?canopyPool(p):mix(fieldPool(p.xz),canopyPool(p),u);
#else
    float pool=0.;
#endif
    uvTipPool=vec4(card.xy,tip,pool);
#ifndef UNDERGROWTH
    // Birch cards keep their existing bends and anchors. All passes use
    // the same smaller hanging leaves in the bottom left atlas cell.
    if(role==2 && card.x<1. && (world[1].w==6. || world[1].w==7.))
        uvTipPool.xy+=vec2(-1.,1.)/3.;
#endif
    paint=vec4(colour,1.);
    float clearance=100.;
    if(role==1 && LAYER(9)){
        vec2 radii=randomRole.x>0.?randomRole.xy:vec2(1.8,1.4);
        float radius=max(radii.x*max(length(basis[0]),length(basis[2])),radii.y*length(basis[1]));
        clearance=distance(root,veg.eye.xyz)-radius;
    }
    // Preserve the integer palette. Mountain pines encode the bough's
    // height in the fraction, and the dense fir marks its snow cushions.
    float paletteCode=world[1].w;
    if(role==2 && paletteCode==14.) paletteCode+=.5*randomRole.x;
    if(paletteCode==15. && randomRole.x<0.) paletteCode+=.5;
    // (a leaf card has no lump to clear: it carries its random number there)
    if(role==2) clearance=fract(randomRole.y);
    blendData=vec4(world[0].w,clearance,origin.y,paletteCode);
#ifdef UNDERGROWTH
    blendData.x=world[0].w>=1.?0.:world[0].w;
    // Keep the variation through the shared tree pigment calculation.
    blendData.w=role==2 ? 13.+world[1].w : 0.;
    // The fragment shader uses 1 for trees, 2 for plants and 3 for seed heads.
    paint.a=randomRole.x>1.5 ? 3. : 2.;
#endif
}
