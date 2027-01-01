// Include after tree_common and vegetation_light. Return linear albedo.
// The shared game light, shadow and fog passes handle illumination.
float timberCloud(vec3 p){
    float h=floor(p.y);
    vec2 xy=p.xz+mod(h,256.)*vec2(17.,31.);
    float t=fract(p.y);
    return mix(cloud(xy),cloud(p.xz+mod(h+1.,256.)*vec2(17.,31.)),t*t*(3.-2.*t));
}
vec3 propPigment(vec3 worldPos, vec3 normal, vec2 uv, int kind, int area, vec3 sunDir, float pool) {
    vec3 n=normalize(normal);
    vec2 p=worldPos.xz+worldPos.y*vec2(.57,.83);
    float bed=cloud(3.2*p);
    float grain=cloud(p*17.+bed);
    float speck=cloud(p*68.+grain*.73);
    float stain=.52*bed+.33*grain+.15*speck;
    bool rock=kind==7;
    bool stump=(kind==6 && uv.x>6.) || (kind==1 && uv.x>=80.);
    bool smallTimber=kind==1 && uv.x>=72.;
    bool timber=(kind==1 && uv.x>=64.) || (kind==6 && uv.x>2.);
    if(timber){
        grain=timberCloud(worldPos*19.+bed*.67);
        speck=timberCloud(worldPos*71.+grain*.61);
    }
    vec3 c;
    if(rock){
        // Fractured planes, narrow quartz seams and a few dark inclusions.
        vec3 base=area==1?vec3(.139,.119,.082):
                  area==2?vec3(.145,.106,.079):
                  area==3?vec3(.176,.158,.131):
                  area==4?vec3(.072,.068,.066):vec3(.105,.108,.112);
        float line=abs(fract(uv.y*3.3+uv.x*1.23+bed*.37+.13*grain)-.5);
        float seam=(1.-smoothstep(.004,.034,line))*smoothstep(.2,.56,grain);
        float plane=floor((4.*stain+1.35*n.y)*4.)*.0625;
        c=base*(.57+.72*plane+.20*(speck-.45)-.42*seam);
        c+=base*(.18*smoothstep(.67,.9,speck)+.13*smoothstep(.67,.83,grain));
    }else{
        bool sawn=kind==6;
        // The same splits and paint field as a standing tree. Exposed wood
        // has much less contrast, and rings occupy only the cut ends.
        vec3 bark=area==1?vec3(.167,.090,.054):
                  area==2?vec3(.124,.065,.036):
                  area==3?vec3(.296,.221,.151):
                  area==4?vec3(.137,.087,.059):vec3(.159,.116,.087);
        if(sawn && timber){
            // Broken fibres and interrupted, off-centre grain on damp cuts.
            vec2 q=uv-vec2(stump?8.:4.,0.);
            vec2 heart=q+vec2(.24,-.16);
            float r=length(heart*vec2(.95,1.13))+.11*(grain-.5)+.055*(speck-.5);
            float phase=30.*r+1.68*sin(10.*r)+1.4*grain;
            float ring=smoothstep(.40,.97,cos(phase))*smoothstep(.26,.74,speck);
            float line=abs(heart.y+.36*heart.x+.053*(grain-.5));
            float crack=(1.-smoothstep(.003,.023,line))*smoothstep(.02,.58,heart.x);
            float rim=smoothstep(.61,1.,length(q)+.16*(grain-.5));
            c=mix(vec3(.211,.133,.070),.65*bark,rim);
            c*=.79+.36*grain+.16*(speck-.5)-.31*ring-.52*crack;
        }else if(sawn){
            vec2 q=uv+vec2(.068,-.076);
            float radius=length(q)+.036*(grain-.5);
            float ring=smoothstep(-.05,.78,cos(radius*39.+sin(radius*12.)));
            float check=abs(q.y+.29*q.x+.026*(speck-.5));
            float split=(1.-smoothstep(.003,.026,check))*smoothstep(.10,.76,q.x);
            c=mix(vec3(.425,.253,.127)*(1.12-.45*ring-.64*split),.62*bark,smoothstep(.76,.95,radius));
        }else{
            float groove=cloud(vec2(uv.x*40.,uv.y*3.)+bed*.45);
            c=barkPaint(bark,uv.x,uv.y,0.);
            c*=.91+.24*grain-.29*smoothstep(.66,.89,groove);
            if(kind==2)c=mix(c,vec3(.285,.163,.096),.34);
        }
        c=treePigment(c,n,6,0,1.,0.,pool,sunDir,vec4(1.08,.86,.65,1.));
    }
    float up=smoothstep(-.12,.89,n.y+.48*(grain-.5));
    if(timber){
        // Start from the Mirelands pigment, then warm the exposed wood a little.
        // Standing wood6 uses look22 and the same neutral grey-brown wash.
        const vec3 luma=vec3(.2126,.7152,.0722);
        vec3 dry=treePigment(vec3(.285,.117,.053),n,6,0,1.,0.,pool,sunDir,vec4(.78,.56,.34,1.));
        dry=mix(dry,dot(dry,luma)*vec3(1.09,.993,.804),.68);
        dry*=vec3(1.072,1.012,.914);
        float lightness=dot(c*vec3(.67,.68,.63),luma);
        c=dry*(lightness/dot(dry,luma));
        if(area==1||area==2){
            // Grow across the grain and over the broken ridge. Side shelves
            // retain deep patches even where the top is fully sunlit.
            float field=timberCloud(worldPos*(stump?8.5:3.35)+vec3(.72,4.5,1.8)+.34*grain);
            float cushion=.59*field+.09*bed+.20*grain+.12*speck;
            float edge=cushion+.13*(n.y-.61)+.023*dot(n.xz,vec2(.71,-.70));
            float moss=smoothstep(.483,.566,edge+(stump?(kind==6?-.005:.089):smallTimber?.057:-.005));
            vec3 leaf=mix(vec3(.022,.052,.008),vec3(.108,.180,.026),.59*grain+.41*speck);
            if(area==2)leaf*=vec3(.98,.80,.82);
            c=mix(c,leaf,.94*moss*smoothstep(-.38,.36,n.y+.25*(speck-.5)));
        }
    }else if((area==1||area==2) && kind!=6){
        vec2 knots=vec2(uv.y*2.9,uv.x*3.7);
        float tuft=cloud(knots+vec2(grain,stain)*.8);
        float patchiness=rock?stain:.41*tuft+.35*grain+.24*speck;
        float bias=rock?0.:.18*n.y+.099*dot(n.xz,vec2(.71,-.70))-.145;
        float mossPatch=smoothstep(.515,.642,patchiness+bias+.15*(up-.5));
        vec3 moss=mix(vec3(.036,.069,.013),vec3(.15,.217,.046),grain);
        if(area==2)moss=mix(moss,vec3(.103,.071,.032),.65);
        c=mix(c,moss,up*mossPatch*(area==1?.95:.52));
    }
    if(area==5){
        float lip=kind==2 || (rock && uv.x>25.)?.115:0.;
        float cover=smoothstep(.21,.47,n.y+lip+.68*(grain-.5)+.35*(speck-.5));
        c=mix(c,vec3(.455,.519,.578)*(.89+.21*stain),cover);
    }
    return clamp(c,0.,1.);
}
