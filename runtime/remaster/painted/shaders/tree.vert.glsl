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

// A wind clock turned at `rate`. wind.y, wind.z and the gust phase start over after 100 whole turns, so only a
// rate in steps of .01 meets itself there: any other one jumps (1.15 on a clock that started over after one turn
// made every branch jolt each 2.5 s). Never multiply a wrapped clock by a rate that has not been through here.
float turned(float clock,float rate){return clock*(floor(rate*100.+.5)*.01);}

// Shared traveling gust + calm-lull envelope (0..1) coherent across the forest.
void treeWindEnvelope(vec2 worldXZ,vec2 flow,out float gust,out float lull){
    if(veg.look[30].w>0.){
        gust=treeGust(worldXZ,flow);
        float k=628.31853/max(1.,veg.look[30].w);
        vec2 side=vec2(-flow.y,flow.x);
        float x=k*dot(worldXZ,flow)-veg.look[31].x;
        float y=k*dot(worldXZ,side);
        float lullWave=.5+.5*sin(.41*x+.29*y+.85*sin(.73*x+1.83*y));
        lull=smoothstep(.12,.76,lullWave);
    }else{
        gust=.5+.5*sin(dot(worldXZ,vec2(.18,-.21))-veg.wind.z);
        lull=smoothstep(.15,.80,.5+.5*sin(dot(worldXZ,vec2(.07,.09))-veg.wind.z));
    }
}

void main(){
    mat3 basis=mat3(world);
    vec3 origin=world[3].xyz;
    vec3 p=basis*localPos+origin;
    vec3 root=basis*localRoot+origin;
    int role=int(randomRole.z+.5), kind=clamp(int(card.w+.5),0,7);
    vec3 n=normalize(basis*outward);
    vec3 colour=role==0?veg.wood[kind].rgb:veg.middle[kind].rgb;
    float tip=card.z;
    float size=1.;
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
        // Camera clearance must not move cast shadows (size stays 1.0).
#else
        size=opening(root,0.);
        p=root+(p-root)*size;
#endif
    }
    // (CEUS_REMASTER_STILL=1 and a Tree sway of 0 % set every gain below to exactly 0)
    float localH=max(0.,localPos.y);
#ifndef UNDERGROWTH
    bool prop=world[1].w<0.;
    if(!prop && LAYER(7)){
        vec3 origP=p;
        vec2 flow=vec2(cos(veg.wind.w),sin(veg.wind.w));
        vec2 side=vec2(-flow.y,flow.x);
        float gust,lull;
        treeWindEnvelope(origin.xz,flow,gust,lull);
        float calm=mix(.22,1.,lull);
        float treePhase=hash(floor(origin.xz*.5))*6.2831853;
        float seededBoost=world[2].w>0.?1.15:1.;
        // One stiffness for the whole tree, from its height in metres (remaster_tree_stiffness): 0 small and lively,
        // 1 massive. Every part, pass and level gets it with the matrix, so nothing can come apart.
        // ease: what is left of the trunk bend, the branch flex, the leaf flutter and the speed.
        vec4 ease=mix(vec4(1.),veg.look[11],clamp(world[3].w-1.,0.,1.));
        float swing=turned(veg.wind.z,ease.w), swing2=turned(veg.wind.z,2.*ease.w);
        float flex=turned(veg.wind.y,ease.w), flexFast=turned(veg.wind.y,1.15*ease.w), flex2=turned(veg.wind.y,2.*ease.w);

        // Tier 1: Trunk & crown primary cantilever bend (all roles, including shadow pass).
        // Strictly pinned at localPos.y <= 0.0 so trunks never slide off game colliders.
        float trunkAmp=veg.look[31].y*seededBoost*ease.x;
        if(localH>0. && trunkAmp>0.){
            const float H=16.;
            float cantilever=pow(clamp(localH/H,0.,1.),2.0);
            float worldH=localH*max(.1,length(basis[1]));
            float harmonic=sin(swing+treePhase)*.32+sin(swing2-treePhase*.7)*.12;
            float crossWave=sin(swing+treePhase*1.3+1.57)*.24+sin(flex+treePhase)*.08*gust;
            float along=(.18+.82*gust)*calm+harmonic*(.35+.65*gust)*calm;
            float across=crossWave*(.30+.70*gust)*calm;
            vec2 trunkXZ=(flow*along+side*across)*(trunkAmp*cantilever);
            float hLen=length(trunkXZ);
            float trunkY=0.;
            if(hLen>1.e-5){
                float L=max(worldH,.35);
                float theta=clamp(hLen/L,0.,.75);
                trunkXZ=(trunkXZ/hLen)*(L*sin(theta));
                trunkY=L*(cos(theta)-1.);
            }
            p+=vec3(trunkXZ.x,trunkY,trunkXZ.y);
        }

        // Tier 2: Secondary branch / bough flex driven by radial distance from trunk axis.
        // Strictly pinned at localPos.y <= 0.0 so trunk bases stay anchored on colliders.
        float branchAmp=veg.look[31].w*seededBoost*ease.y;
        if(localH>0. && branchAmp>0.){
            float radial=length(localPos.xz);
            float heightGate=smoothstep(.25,1.65,localH);
            float limbReach=pow(clamp(radial/2.8,0.,1.35),1.15)*heightGate;
            if(limbReach>1.e-4){
                vec2 radialDir=localPos.xz/max(radial,1.e-4);
                vec2 tangentDir=vec2(-radialDir.y,radialDir.x);
                float limbPhaseA=dot(radialDir,vec2(1.7,-1.3))+localH*.42+treePhase;
                float limbPhaseB=dot(radialDir,vec2(-1.1,1.9))+localH*.29-treePhase*.7;
                float flexWave=sin(flexFast+limbPhaseA)*.60+sin(swing2+limbPhaseB+gust*2.2)*.40;
                float bobWave=cos(flexFast+limbPhaseB+.9)*.62+sin(swing2-limbPhaseA)*.38;
                float limbCalm=mix(.40,1.,lull);
                float limbGain=branchAmp*limbReach*(.42+.58*gust)*limbCalm;
                vec2 limbXZ=(flow*(.85*flexWave+.28*gust)+side*(.55*bobWave)+tangentDir*(.38*flexWave))*limbGain;
                float limbY=(.78*bobWave-.28*gust*limbCalm)*limbGain;
                p+=vec3(limbXZ.x,limbY,limbXZ.y);
            }
        }

        // Tier 3: Leaf spray flutter synced with traveling gusts and calm lulls.
        if(role==2 && veg.wind.x>0.){
            float localGust,localLull;
            treeWindEnvelope(root.xz,flow,localGust,localLull);
            float leafCalm=mix(.18,1.,localLull);
            float ripple=sin(dot(origP,vec3(1.25,.70,.64))-flex);
            float flutter=sin(dot(origP,vec3(2.35,-1.60,1.95))-flex2);
            float gustSigned=2.*localGust-1.;
            float stormEnergy=smoothstep(.35,1.2,veg.wind.x);
            float leafScale=veg.wind.x*ease.z*tip*veg.look[9].z*size*(world[2].w>0.?1.35:1.);
            float wave=((.24+.38*localGust)*leafCalm
                       +(.42*ripple+.26*flutter*(.45+.55*stormEnergy))*(.28+.72*localGust)*leafCalm
                       +.32*gustSigned*leafCalm)*leafScale;
            float crossFlutter=(ripple*.32+flutter*.28)*(.25+.75*localGust)*leafCalm*leafScale;
            p+=vec3(flow.x*wave+side.x*crossFlutter,
                    -.35*wave+.22*flutter*abs(crossFlutter),
                    flow.y*wave+side.y*crossFlutter);
        }
    }
#endif
#if REMASTER_PASS == 0
    if(role==2){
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
    }
#endif
#ifdef UNDERGROWTH
    float above=localH>0.?max(0.,p.y-origin.y):0.;
    float bend=localH>0.?smoothstep(.0,.55,above):0.;
    float weight=0., glint=0.;
    vec2 push=vec2(0.);
    if((int(grass.debug.y)&256)!=0 && bend>0.) contacts(p,push,weight);
    Meadow m=meadow(false);
    m.lowCut=0.;
    vec3 motion=moveBlade(m,p.xz*100.,origin.xz*100.,above*100.,bend,
                          distance(origin,grass.eye.xyz)*100.,grass.time.x,push,weight,glint);
    p+=motion.xzy*.01;
    // Weather-reactive bush lean + rapid storm leaf rustle, strictly pinned at localPos.y <= 0.
    float bushGain=veg.look[13].x;
    if(localH>0. && bushGain>0. && LAYER(7)){
        vec2 flow=vec2(cos(veg.wind.w),sin(veg.wind.w));
        vec2 side=vec2(-flow.y,flow.x);
        float gust,lull;
        treeWindEnvelope(origin.xz,flow,gust,lull);
        float calm=mix(.20,1.,lull);
        float bushSeed=hash(floor(origin.xz*4.))*6.2831853;
        float flex=pow(clamp(localH/.85,0.,1.),1.45);
        float pressFade=1.-clamp(weight,0.,1.);
        float rock=sin(2.*veg.wind.z+bushSeed)*.35+sin(veg.wind.y+bushSeed*1.3)*.25;
        float leanMag=(.045*(.20+.80*gust)*calm+.022*rock*(.35+.65*gust)*calm)*bushGain*flex*pressFade;
        float sideMag=.024*sin(veg.wind.y+bushSeed+1.57)*(.30+.70*gust)*calm*bushGain*flex*pressFade;
        vec2 bushXZ=flow*leanMag+side*sideMag;
        float storm=smoothstep(.75,2.4,bushGain);
        float leafWeight=role==2?(.35+.65*tip):.20;
        float rustleA=sin(3.*veg.wind.y+dot(p,vec3(4.2,2.7,-3.6))+bushSeed);
        float rustleB=sin(2.*veg.wind.y+dot(p,vec3(-3.1,4.4,2.9))-bushSeed*.5);
        float rustleAmp=(.012+.034*storm)*(.25+.75*gust)*calm*bushGain*flex*leafWeight*pressFade;
        bushXZ+=(flow*rustleA+side*rustleB)*rustleAmp;
        float hLen=length(bushXZ);
        float bushY=0.;
        if(hLen>1.e-5){
            float L=max(above,.18);
            float theta=clamp(hLen/L,0.,.65);
            bushXZ=(bushXZ/hLen)*(L*sin(theta));
            bushY=L*(cos(theta)-1.);
        }
        bushY+=(.45*rustleB)*rustleAmp;
        p+=vec3(bushXZ.x,bushY,bushXZ.y);
    }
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
