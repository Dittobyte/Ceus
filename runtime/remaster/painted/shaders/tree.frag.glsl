#version 460
#include "tree_common.glsl"
#include "vegetation_light.glsl"
#include "prop_common.glsl"
layout(location=0) in vec4 positionRole;
layout(location=1) in vec4 normalKind;
layout(location=2) in vec4 uvTipPool;
layout(location=3) in vec4 paint;
layout(location=4) flat in vec4 blendData;
layout(set=1,binding=25) uniform sampler2D atlas;
#ifndef VIEWER
#if REMASTER_PASS != 2
layout(std140,set=1,binding=6) uniform ObjectData { uvec4 objectData[16]; };
#endif
#if REMASTER_PASS == 1
layout(std140,set=1,binding=3) uniform Scene { uvec4 scene[80]; };
layout(location=1) out uvec4 shadowId;
#elif REMASTER_PASS == 0
layout(std140,set=1,binding=7) uniform Material { vec4 material[32]; };
layout(location=0) out vec4 emission;
layout(location=1) out vec4 albedo;
layout(location=2) out vec4 normal;
layout(location=3) out vec4 objectId;
layout(location=4) out vec4 extra;
#endif
#else
layout(location=0) out vec4 preview;
vec4 shadePreview(vec3 c,vec3 p,vec3 n,int role,vec3 diffuse,vec3 residual);
#endif


#if REMASTER_PASS == 0 && !defined(VIEWER)
layout(set=1,binding=26) uniform sampler2D leafNormal;
// Cotangent frame from the deformed positions. Signed determinant keeps
// mirrored cards aligned to the painted veins, including their backs.
vec3 cardSlope(vec2 uv,vec2 du,vec2 dv,vec3 dx,vec3 dy,float amount){
    float det=du.x*dv.y-du.y*dv.x;
    vec3 t=dx*dv.y-dy*du.y,b=dy*du.x-dx*dv.x;
    vec2 texels=vec2(textureSize(leafNormal,0));
    vec2 a=du*texels,c=dv*texels;
    float lod2=max(dot(a,a),dot(c,c));
    float fade=1.-smoothstep(5.,80.,lod2);
    vec3 nn=textureGrad(leafNormal,uv,du,dv).xyz*2.-1.;
    nn*=inversesqrt(max(.001,dot(nn,nn)));
    t*=inversesqrt(max(1.e-18,dot(t,t)));
    b*=inversesqrt(max(1.e-18,dot(b,b)));
    return (t*nn.x+b*nn.y)*sign(det)*(gl_FrontFacing?1.:-1.)*amount*fade;
}
// Use the pigment itself as relief height, including the split and lip.
// Invert the two screen derivatives on the local tangent plane.
vec3 barkSlope(vec3 n,vec3 dx,vec3 dy,float h,float amount){
    vec3 a=cross(dy,n),b=cross(n,dx);
    float det=dot(dx,a);
    vec3 slope=(dFdx(h)*a+dFdy(h)*b)*sign(det)/max(1.e-9,abs(det));
    return -slope*amount*inversesqrt(2500.+dot(slope,slope));
}
#endif

vec3 packNormal(vec3 n){
    vec2 oct=n.xy/(abs(n.x)+abs(n.y)+abs(n.z));
    if(n.z<=0.)oct=(1.-abs(oct.yx))*mix(vec2(-1.),vec2(1.),greaterThanEqual(oct,vec2(0.)));
    uvec2 bits=uvec2(roundEven((oct+1.)*2047.));
    return vec3(bits.x>>4,((bits.x&15u)<<4)|(bits.y>>8),bits.y&255u)/255.;
}
// The game adds its rim light where a normal turns away from the camera.
// A crown seen from below would be covered by it, white in the sun and cyan
// in the shade. Turn the normal until it faces the eye by `least`, and keep
// its share of direct sun so the lit side of the crown stays lit.
vec3 limitRim(vec3 n,vec3 toward,float least){
    float lit=max(0.,dot(n,SUN));
    for(int i=0;i<3;++i){
        n=normalize(n+SUN*max(0.,lit-dot(n,SUN)));
        n=normalize(n+toward*1.25*max(0.,least-dot(n,toward)));
    }
    return n;
}
// Long ridges and dark furrows of old bark. u and v are metres.
float oldBark(vec2 uv,float footprint){
    float warp=cloud(uv*vec2(2.3,1.1));
    float ridge=cloud(vec2(uv.x*9.+2.2*warp,uv.y*1.5));
    float cross_=cloud(vec2(uv.x*6.+5.,uv.y*6.5+2.*warp));
    float fibre=cloud(vec2(uv.x*38.+ridge*2.,uv.y*5.));
    float furrow=smoothstep(.24,.50,ridge)*mix(.72,1.,smoothstep(.20,.42,cross_));
    float patches=cloud(uv*vec2(.9,.55)+7.);
    float fine=1.-smoothstep(.008,.03,footprint);
    return mix(.42,1.24,furrow)*(1.+.42*fine*(fibre-.5))*(.72+.60*patches);
}
void main(){
#if REMASTER_PASS == 1
    // Close crowns use the same alpha-cut sprays as the colour pass.
    if(positionRole.w>1.5 && texture(atlas,uvTipPool.xy*(768./float(textureSize(atlas,0).x))).a<veg.look[9].x)discard;
    uint group=scene[73].w!=0u?scene[73].w:objectData[5].x;
    shadowId=uvec4(group==2u||group==3u?group:255u,0u,0u,0u);
#else
    int role=int(positionRole.w+.5);
    vec3 p=positionRole.xyz;
    vec2 uv=uvTipPool.xy;
    if(positionRole.w>1.5) uv*=768./float(textureSize(atlas,0).x);
    vec4 sampleLeaf=vec4(1.);
#if REMASTER_PASS == 0 && !defined(VIEWER)
    vec3 dx=dFdx(p),dy=dFdy(p),slope=vec3(0.);
    vec2 du=dFdx(uv),dv=dFdy(uv);
    float relief=1.-smoothstep(9.,30.,distance(veg.eye.xyz,p));
#endif
    if(role==2){
#if REMASTER_PASS != 1
        if(seededCard(uvTipPool.xy)){
            // A card seen from its edge is a streak. Thin it out leaf by leaf as it turns away,
            // in both camera passes alike. The shadow keeps every leaf.
            vec3 face=cross(dFdx(p),dFdy(p)), sight=veg.eye.xyz-p;
            float facing=abs(dot(face,sight))*inversesqrt(max(1.e-20,dot(face,face)*dot(sight,sight)));
            if(cloud(uv*vec2(66.,88.)+blendData.y*40.)*.9>smoothstep(.25,.70,facing))discard;
        }
#endif
        sampleLeaf=texture(atlas,uv,-.55);
        if(!LAYER(2)||sampleLeaf.a<veg.look[9].x)discard;
#if REMASTER_PASS == 0 && !defined(VIEWER)
        if(veg.look[13].z>0. && relief>0.)
            slope=cardSlope(uv,du,dv,dx,dy,veg.look[13].z*relief);
#endif
    }
    if(role==0 && LAYER(9) && veg.body.w>.5 && p.y>blendData.z+1.85){
        vec3 ray=veg.body.xyz-veg.eye.xyz;
        vec3 rel=p-veg.eye.xyz;
        float t=dot(rel,ray)/max(.0001,dot(ray,ray));
        if(t>0. && t<1.){
            float width=mix(.34,.76,smoothstep(1.85,3.4,p.y-blendData.z));
            width+=veg.look[31].z+.18*(cloud(p.xz*6.+p.y)-.5);
            width*=smoothstep(1.85,2.2,p.y-blendData.z)*(1.-smoothstep(.94,1.,t));
            if(length(rel-ray*t)<width)discard;
        }
    }
    if(role==1){
        if(!LAYER(1))discard;
        if(LAYER(9)&&veg.body.w>.5&&blendData.y<distance(veg.eye.xyz,veg.body.xyz)+2.2){
            float ragged=.5*(cloud(p.xz*3.+p.y)-.5);
            // Clear the whole lump near the eye. Erode its edge in world space.
            if(blendData.y<1.+.85*cloud(p.xz*4.+p.y))discard;
            if(opening(p,ragged+.20)<.5)discard;
        }
    }
    float boundary=blendData.x;
    if(boundary!=0.){
        float noise=fract(52.9829189*fract(dot(floor(gl_FragCoord.xy),vec2(.06711056,.00583715))));
        if((noise<abs(boundary))!=(boundary>0.))discard;
    }
#if REMASTER_PASS == 0
    vec3 n=normalize(normalKind.xyz);
    vec3 c=paint.rgb;
    // Negative palette values identify scenery wood and stone.
    bool prop=blendData.w<0.;
    if(prop){
        c=propPigment(p,n,uv,int(normalKind.w+.5),int(veg.time.z),SUN,uvTipPool.w);
    }else if(role==0 && LAYER(8)){
        if(normalKind.w==6. && uv.y < -4.){
            float radius=uv.x+.022*cloud(p.xz*7.);
            float rings=.5+.5*cos(54.*radius);
            c*=mix(vec3(1.9,1.64,1.38)*(1.-.25*rings),vec3(.62),smoothstep(.85,.98,radius));
        }else c=barkPaint(c,uv.x,uv.y,normalKind.w<.5?1.:0.);
#if !defined(VIEWER)
        if(uv.x>=32. && uv.x<48.)c*=oldBark(uv-vec2(32.,0.),max(abs(du.x),abs(dv.x)));
#endif
        int species=int(blendData.w);
        if(species==4 || species==5 || species==12){
            // Long streaks with a narrow raised grain. Filter the fine layer
            // when the trunk covers only a few pixels in a distant view.
            vec2 bark=uv*vec2(27.,7.2);
            float field=cloud(bark);
            float fleck=cloud(vec2(1.88,2.35)*bark+field);
#ifndef VIEWER
            float grain=1.-smoothstep(.012,.036,max(abs(du.x),abs(dv.x)));
#else
            float grain=1.-smoothstep(.012,.036,max(abs(dFdx(uv).x),abs(dFdy(uv).x)));
#endif
            float mark=.72*(field-.5)+.69*grain*(fleck-.5);
            c*=1.+clamp(mark,-.46,.54);
        }
#ifndef VIEWER
        if(veg.look[13].y>0.){
            float h=dot(c,vec3(.27,.64,.09))/max(.01,dot(paint.rgb,vec3(.27,.64,.09)));
            // The deferred rim reacts sharply at grazing angles. Let the
            // mesh carry it as a stroke. Filter the relief before one pixel
            // spans the full width of a groove on a receding branch.
            float facing=abs(dot(n,normalize(veg.eye.xyz-p)));
            vec2 texel=max(abs(du),abs(dv));
            float footprint=max(texel.x,.28*texel.y);
            float resolve=(1.-smoothstep(.006,.019,footprint))*smoothstep(.43,.84,facing);
            float amount=min(1.,veg.look[13].y*1.35)*relief*resolve;
            slope=barkSlope(n,dx,dy,h,amount);
            // Occlude narrow splits even under diffuse sky light.
            c*=1.-amount*.40*(1.-smoothstep(.62,.98,h));
        }
#endif
    }
    if(role==1){
        vec2 q=p.xz+p.y*vec2(.45,.81);
        float l=.6*smoothstep(.25,.75,cloud(q*4.6))+.4*smoothstep(.3,.7,cloud(q*9.7+4.));
        c*=LAYER(2)?mix(vec3(.20,.30,.42),vec3(.7),l*.8):vec3(.8);
    }
    if(role==2)c*=sampleLeaf.rgb*veg.look[9].y;
    int mode=int(veg.debug.x);
    if(mode==1)c=vec3(1.,0.,1.);
    if(mode==2)c=vec3(uvTipPool.z);
    if(mode==3)c=paint.rgb;
    if(mode==4)c=role==0?vec3(.7,.2,.1):role==1?vec3(.2,.3,.9):vec3(.2,.9,.2);
    if(mode==5)c=.5+.5*cos(veg.debug.z*2.+vec3(0.,2.,4.));
    vec3 base=c, residual=vec3(0.);
    if(mode==0&&LAYER(10)){
        float d=distance(p,veg.eye.xyz)/max(1.,veg.fog.w);
        c=mix(c,vec3(dot(c,vec3(.3,.6,.1))),smoothstep(.12,1.,d)*veg.look[10].w);
    }
    if(!prop&&mode==0&&LAYER(5)){
        // Pigment only. The deferred pass supplies light and weather.
        int kind=clamp(int(normalKind.w+.5),0,7);
        c=treePigment(c,n,kind,role,p.y-blendData.z,uvTipPool.z,uvTipPool.w,
                      SUN,veg.look[16+kind]);
        // The green of the seeded oaks and slim trees.
        if(role==2 && kind==7 && seededCard(uvTipPool.xy)) c*=vec3(.50,1.,.46);
        if(role==2 && seededCard(uvTipPool.xy)) {
            float sunward=smoothstep(.18,.90,dot(n,SUN))*veg.sunDir.w;
            c*=mix(vec3(1.),vec3(.98,.91,.62),sunward);
            // Preserve dusk. Limit the sun-facing oak pigment before deferred exposure.
            if(kind==1 || kind==7) {
                float noon=smoothstep(.32,.68,SUN.y)*(1.-veg.eye.w);
                float lit=noon*max(sunward,smoothstep(.08,.31,c.g));
                c*=mix(vec3(1.),vec3(.80,.90,.52),lit);
            }
        }
        int palette=int(blendData.w);
        if(role==2 && palette<2 && kind!=5){
            // Blue sky light fills the crown at midday. Warm its shaded green.
            float midday=smoothstep(.32,.68,SUN.y)*(1.-veg.eye.w);
            float shade=1.-smoothstep(.0,.55,dot(n,SUN));
            c*=mix(vec3(1.),vec3(1.55,1.28,.74),midday*shade);
        }
        if(palette>=1 && palette<=5){
            vec4 tint=veg.look[23+palette];
            c*=role==0?vec3(tint.w):tint.rgb;
            if(palette==2 && role==0)c*=vec3(1.,.44,.35);
            if(palette==5 && role!=0){
                // Golden planes facing the sun, olive in the deep crown.
                float sunward=smoothstep(-.35,.96,dot(n,SUN)+.16*n.y);
                c*=mix(vec3(.47,.487,.54),vec3(.99,.94,.93),sunward);
            }
        }else if(palette>=6 && palette<=9){
            if(role==0){
                if(palette==6)c*=.425;
                if(palette==7)c*=.62;
            }else{
                float gain=veg.look[15][palette-6];
                vec3 tint=palette<=7?vec3(.56,.91,.78):vec3(.74,.96,1.19);
                c*=tint*gain;
                // Reduce glare across sun-facing edges of the outer sprays.
                float edge=smoothstep(.11,.34,dot(c,vec3(.27,.64,.09)));
                c*=1.-.38*edge;
                // Warm the exposed upper surface and translucent tips. Leave
                // the interior cool. The deferred renderer supplies the shadow.
                float side=dot(normalize(n+vec3(0.,.38,0.)),SUN);
                float sunward=smoothstep(.18,.92,side);
                float thin=smoothstep(.34,.96,uvTipPool.z)*smoothstep(.06,.69,-side);
                float day=(1.-veg.eye.w)*smoothstep(.18,.90,veg.sun.g);
                float exposure=day*max(sunward,.74*thin);
                if(palette<=7){
                    // Bring bright birch leaves back towards green while
                    // retaining the luminance of the sunlit surface.
                    const vec3 luma=vec3(.2126,.7152,.0722);
                    vec3 fresh=c*vec3(3.05,2.14,1.16);
                    float value=dot(c*vec3(4.1,2.15,.60),luma);
                    fresh*=value/max(.00001,dot(fresh,luma));
                    c=mix(c,fresh,exposure);
                }else c*=mix(vec3(1.),vec3(3.15,2.10,.60),exposure);
            }
        }else if(palette==14 || palette==15){
            if(role==0){
                if(palette==14){
                    // Mountain bark has long deep grooves, including the
                    // lower shaft where the branch marks are scarce.
                    float line=cloud(uv*vec2(23.,1.65));
                    float split=cloud(uv*vec2(51.,4.3));
                    float etched=smoothstep(.34,.59,.67*line+.33*split);
                    c*=vec3(.66,.73,.84)*mix(.29,1.38,etched);
                }else{
                    c*=vec3(1.45,1.52,1.58);
                    if(fract(blendData.w)>.25){
                        float edge=.16+.36*cloud(p.xz*7.+p.y);
                        float frost=1.-smoothstep(edge-.18,edge+.26,p.y-blendData.z);
                        c=mix(c,vec3(.49,.57,.68),.83*frost);
                    }
                }
            }else if(kind==3){
                // Cold, dark needle undersides and a little light on the tips.
                c*=mix(vec3(.37,.64,.92),vec3(.64,.91,1.08),uvTipPool.z);
                if(palette==14){
                    // Silver up-facing tufts over dark, horizontal boughs.
                    float face=smoothstep(.08,.82,n.y);
                    float sun=smoothstep(-.25,.84,dot(n,SUN));
                    float top=smoothstep(.60,.90,2.*fract(blendData.w));
                    vec3 needles=mix(vec3(.013,.052,.042),vec3(.271,.335,.248),top);
                    c=mix(c*vec3(.56,.68,.74),needles,face*(.48+.40*sun));
                }else{
                    // Blue-grey needles under the snow.
                    c=mix(c*vec3(.59,.67,.80),vec3(.031,.066,.084),.32);
                }
            }else if(kind==5){
                if(fract(blendData.w)>.25){
                    // Light on the rounded snow loads of the dense fir.
                    float snow=cloud(p.xz*3.9+p.y);
                    c=mix(c*vec3(.90,.96,1.04),vec3(.54,.63,.71),.13+.14*snow);
                }else c*=vec3(.52,.57,.64);
            }
        }else if(palette==13){
            // Variation comes from the root, independent of draw order.
            float tone=fract(blendData.w);
            int area=int(veg.time.z+.5);
            if(kind==3 && paint.a<2.5){
                // Painterly multi-dome rounded bushes: biome-matched shadow/mid/highlight
                // ramps wrapping around smooth outward dome normals.
                float lum=dot(c,vec3(.27,.64,.09));
                float detail=mix(.56,1.38,smoothstep(.018,.24,lum));
                float sunward=smoothstep(-.45,.88,dot(n,SUN)+.22*n.y);
                float height=max(0.,p.y-blendData.z);
                float patchN=cloud(p.xz*2.6+p.y*1.9);
                float dappled=.88+.20*uvTipPool.w;
                vec3 belly,midCol,litCol;
                if(area==2){
                    // Crimson Mirelands: fiery crimson, burnt orange & warm amber clusters.
                    float hue=clamp(tone+.14*(patchN-.5),0.,1.);
                    if(hue<.5){
                        float t=hue*2.;
                        belly=mix(vec3(.115,.016,.014),vec3(.135,.034,.010),t);
                        midCol=mix(vec3(.365,.046,.018),vec3(.415,.112,.016),t);
                        litCol=mix(vec3(.590,.125,.032),vec3(.640,.245,.036),t);
                    }else{
                        float t=(hue-.5)*2.;
                        belly=mix(vec3(.135,.034,.010),vec3(.125,.052,.012),t);
                        midCol=mix(vec3(.415,.112,.016),vec3(.385,.185,.022),t);
                        litCol=mix(vec3(.640,.245,.036),vec3(.615,.365,.058),t);
                    }
                }else if(area==3){
                    // Cobalt Coastlands: coastal deep green & warm sage scrub.
                    belly=vec3(.020,.072,.066);
                    midCol=mix(vec3(.048,.158,.092),vec3(.105,.192,.098),tone);
                    litCol=mix(vec3(.165,.265,.122),vec3(.235,.295,.135),tone);
                }else if(area==4){
                    // Coronet Highlands: russet & golden-olive alpine scrub.
                    float hue=clamp(tone+.12*(patchN-.5),0.,1.);
                    belly=vec3(.048,.045,.028);
                    midCol=mix(vec3(.195,.085,.028),vec3(.175,.165,.046),hue);
                    litCol=mix(vec3(.345,.175,.052),vec3(.325,.275,.078),hue);
                }else if(area==5){
                    // Alabaster Icelands: dark evergreen shrubs with snow-frosted upper caps.
                    belly=vec3(.014,.028,.042);
                    midCol=mix(vec3(.028,.062,.068),vec3(.042,.078,.064),tone);
                    litCol=vec3(.078,.122,.105);
                }else{
                    // Obsidian Fieldlands (1) & Jubilife Village (6): lush sunlit summer
                    // emerald & warm olive highlights with deep cool shaded bellies.
                    belly=area==6?vec3(.030,.090,.062):vec3(.026,.082,.056);
                    midCol=mix(vec3(.068,.195,.062),vec3(.125,.245,.058),tone);
                    litCol=mix(vec3(.225,.345,.078),vec3(.315,.385,.092),tone);
                    if(area==6){
                        midCol*=vec3(.96,1.04,1.02);
                        litCol*=vec3(.96,1.03,1.04);
                    }
                }
                vec3 bushCol=sunward<.5
                    ?mix(belly,midCol,sunward*2.)
                    :mix(midCol,litCol,(sunward-.5)*2.);
                c=bushCol*detail*dappled*(.92+.16*patchN);
                if(area==5){
                    // Crisp snow-frosted upper cap driven by dome normal, height & cloud breakup.
                    float snowField=n.y*.78+smoothstep(.18,.85,height)*.34
                                   +.28*(patchN-.5)+.10*(tone-.5);
                    float snowCap=smoothstep(.50,.74,snowField);
                    vec3 snowCol=mix(vec3(.30,.38,.50),vec3(.72,.79,.88),sunward)
                                *mix(.86,1.08,smoothstep(.02,.22,lum));
                    c=mix(c,snowCol,snowCap*.90);
                }else{
                    // Ease bright midday glare gently so deferred lighting never clips.
                    float midday=smoothstep(.32,.68,SUN.y)*(1.-veg.eye.w);
                    float glare=smoothstep(.26,.58,dot(c,vec3(.2126,.7152,.0722)));
                    c*=1.-.18*midday*glare;
                }
            }else{
                // Warm the shaded leaves away from the blue hiding grass.
                c*=mix(vec3(1.45,1.21,.65),vec3(2.05,1.36,.41),tone);
                if(area==2) c*=vec3(1.32,.88,.87);
                else if(area==4) c*=vec3(1.24,.94,.72);
                else if(area==5) c*=vec3(.62,.78,.94);
                // Keep the light tips closer to the surrounding grass.
                c*=mix(vec3(1.),vec3(.86,.98,1.28),smoothstep(.11,.34,c.g));
                // Ease the bright yellow-green fronds toward the grass.
                // Keep the light on their lower leaves and on flowering stems.
                if(paint.a<2.5){
                    float light=smoothstep(.045,.19,c.g);
                    float value=dot(c,vec3(.2126,.7152,.0722));
                    c=mix(c,vec3(value),.085*light)*(1.-.31*light);
                }
                if(paint.a>2.5) c=vec3(1.45,1.24,.53)*min(.38,c.g*2.3);
            }
        }else if(palette==12){
            if(role==0)c*=2.45;
            else{
                float sunward=smoothstep(-.40,.96,dot(n,SUN)+.26*n.y);
                float lum=dot(c,vec3(.27,.64,.09));
                float top=smoothstep(3.1,6.3,p.y-blendData.z);
                vec3 rust=vec3(.255,.040,.003);
                vec3 apricot=mix(vec3(.68,.118,.019),vec3(.93,.253,.086),top);
                c=mix(rust,apricot,mix(sunward,top,.26))
                    *mix(.58,1.38,smoothstep(.024,.27,lum));
                float gray=dot(c,vec3(.2126,.7152,.0722));
                // Warm evening light already saturates the orange.
                float day=smoothstep(.58,.94,veg.sun.g)*(1.-veg.eye.w);
                c=max(vec3(0.),mix(vec3(gray),c,1.+.12*day));
            }
        }else if(role==0 && palette>=10){
            float height=p.y-blendData.z;
            float soil=1.-smoothstep(.05,.54,height+.10*cloud(p.xz*5.));
            if(palette==10){
                float grain=cloud(vec2(uv.x*7.,uv.y*2.3));
                c*=vec3(2.35,2.45,2.46)*mix(.76,1.12,grain);
                // Keep the grain in the cool, shaded root. A flat white tint
                // caught the rim and turned the flare into a bright disk.
                c*=mix(vec3(1.),vec3(.56,.69,.74),soil);
            }else{
                float frost=smoothstep(.47,.72,.54*n.y+.59*cloud(p.xz*3.+height));
                c=mix(c,vec3(.71,.77,.79),max(soil,frost));
            }
        }
        if(role==0 && kind==6 && palette==0 && uv.x>=64.){
            float value=dot(c,vec3(.2126,.7152,.0722));
            c=mix(c,value*vec3(1.09,.993,.804),.68);
        }
        if((palette==4 || palette==5 || palette==12) && veg.eye.w>0.){
            // Only the Mirelands round crowns. The game still supplies
            // moonlight and cast shadows. Keep the warm side of the bark.
            float moon=smoothstep(.34,.88,veg.eye.w);
            if(role==0){
                float side=dot(n.xz,SUN.xz)/max(.05,length(SUN.xz));
                float key=smoothstep(-.26,.82,side);
                vec3 gain=mix(vec3(1.23,1.16,1.03),vec3(2.76,2.12,1.41),key);
                c*=mix(vec3(1.),gain,moon);
            }else if(palette!=12){
                float lit=smoothstep(.00,.72,dot(n,SUN)+.18*n.y);
                vec3 gain=mix(vec3(1.48,.97,.75),vec3(2.02,2.03,1.29),lit);
                c*=mix(vec3(1.),gain,moon);
            }
        }
#ifndef VIEWER
        // Weather-reactive foliage/bark wetness & progressive snow dusting (veg.look[12]).
        // Branched out at zero cost when clear (rainWet == 0 && snowDust == 0).
        vec4 wx=veg.look[12];
        float rainWet=clamp(wx.x,0.,1.),snowDust=clamp(wx.z,0.,1.),storm=clamp(wx.w,0.,1.);
        if(rainWet>.005){
            float wetAmt=rainWet*(role==0?(.24+.10*storm):(.16+.08*storm));
            c*=mix(vec3(1.),vec3(.78,.82,.86),wetAmt);
        }
        if(snowDust>.005){
            float h=max(0.,p.y-blendData.z);
            float nBreak=cloud(p.xz*2.1+p.y*1.35);
            bool isBush=int(blendData.w)==13 && int(normalKind.w+.5)==3;
            float upMask;
            if(role==0){
                upMask=smoothstep(.42,.80,n.y+.22*(nBreak-.5))*.62;
            }else if(isBush){
                float crest=n.y*.74+smoothstep(.15,.82,h)*.30+.26*(nBreak-.5);
                upMask=smoothstep(.38,.72,crest)*.90;
            }else{
                float crest=n.y*.68+uvTipPool.z*.26+.28*(nBreak-.5);
                upMask=smoothstep(.34,.74,crest)*.82;
            }
            float frostAmt=clamp(upMask*snowDust*(.78+.22*storm),0.,.92);
            if(frostAmt>.005){
                float sunward=smoothstep(-.35,.88,dot(n,SUN)+.22*n.y);
                vec3 snowCol=mix(vec3(.34,.42,.54),vec3(.76,.82,.90),sunward)*(.92+.14*nBreak);
                c=mix(c,snowCol,frostAmt);
            }
        }
#endif
    }
#ifdef VIEWER
    preview=mode==0?shadePreview(base,p,n,role,c,residual):vec4(c,1.);
#else
    uint id=objectData[5].y;
    emission=vec4(0.,0.,0.,1.);
    // The first grass batch can use a different light category on each frame.
    // Always let the game light woodland plants as short grass.
    uint category=paint.a>1.5 ? 3u : uint(material[23].z);
    albedo=vec4(c,(float(category*4u)+67.)/255.);
    vec3 form=treeNormal(n,role);
    if(role==2 && blendData.w>=14.){
        // Limit the deferred rim on thin sprays seen against sky.
        vec3 toward=normalize(veg.eye.xyz-p);
        float rim=.29;
        form=normalize(form+toward*max(0.,rim-dot(form,toward)));
    }
    if(role==0 && !prop){
        // The root profile turns outward near the ground. Its old radial
        // normal kept the deferred grazing rim across the entire bevel.
        vec3 face=cross(dx,dy);
        face*=sign(dot(face,n))*inversesqrt(max(1.e-20,dot(face,face)));
        form=normalize(mix(n,face,.60*(1.-smoothstep(.0,.60,p.y-blendData.z))));
    }
    if(role==0 && blendData.w==10.){
        // Keep a highlight along a curved branch without a white edge.
        vec3 eye=normalize(veg.eye.xyz-p);
        float edge=mix(.53,.32,smoothstep(.06,.5,p.y-blendData.z));
        form=normalize(form+eye*max(0.,edge-dot(eye,form)));
    }
    form=normalize(form+slope-form*dot(slope,form));
    bool woodland=blendData.w<2. || (blendData.w>=6. && blendData.w<10.);
    bool lushBush=int(blendData.w)==13 && int(normalKind.w+.5)==3;
    if((woodland || lushBush) && !prop && (role==2 || role==0))
        form=limitRim(form,normalize(veg.eye.xyz-p),lushBush?.34:.40);
    normal=vec4(packNormal(form),1.);
    objectId=vec4(0.,0.,float(id>>8u),float(id&255u))/255.;
    extra=vec4(residual,1.);
#endif
#endif
#endif
}
