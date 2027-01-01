vec4 leafInk(vec2 uv, float cell){
    // Isolate the first left leaf of the owner's twig. Use the same centre curve
    // and width as leafSheet so a neighbouring leaf cannot enter the crop.
    int kind=cell>2.?0:int(cell);
    vec4 rib=kind==0?vec4(.51,.05,-.22,.31):
             kind==1?vec4(.49,.08,-.19,.39):vec4(.50,.06,-.19,.24);
    vec2 shape=kind==0?vec2(.137,.08):kind==1?vec2(.157,.06):vec2(.106,.07);
    float t=.5+.5*uv.x;
    float centre=mix(rib.x,rib.y,t)+rib.z*t*(1.-t);
    float width=pow(max(0.,4.*t*(1.-t)),1.18);
    vec2 st=vec2(centre+uv.y*shape.x,shape.y+rib.w*t);
    vec4 ink=texture(leafT,(st+vec2(kind,0))/3.);
    float a=ink.a*(1.-smoothstep(width-.08,width+.02,abs(uv.y)));
    float vein=1.-smoothstep(.015,.085,abs(uv.y-.09*sin(3.14*t)));
    ink.rgb*=1.+vein*.52+.15*uv.y;
    return vec4(ink.rgb,a);
}
