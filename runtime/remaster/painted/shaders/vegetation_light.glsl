// Shared by painted plants. All inputs and outputs are linear.
// sun and sky are relative to clear daylight. Their w is relative power.
vec3 paintShoulder(vec3 c) {
    vec3 over=max(c-.73,vec3(0.));
    return c-over+over/(1.+3.7*over);
}
void vegetationLight(vec3 paint, float pool, float night, vec4 sun, vec4 sky,
                     float rain, float groundMatch, vec3 ambientGain, vec3 directGain,
                     float ceiling, out vec3 diffuse, out vec3 indirect) {
    vec3 skyRGB=max(sky.rgb*sky.w,vec3(0.));
    vec3 sunRGB=max(sun.rgb*sun.w,vec3(0.));
    vec3 ambient=ambientGain*skyRGB;
    vec3 direct=directGain*sunRGB;
    // Saturate moonlit foliage toward the owner's cool night palette.
    // The lift still tends to zero with the probe and never bypasses it.
    vec3 moon=vec3(.20,.93,1.09)*dot(paint,vec3(.33,.59,.08));
    paint=mix(paint,moon,.56*night*(1.-groundMatch));
    skyRGB*=mix(vec3(1.),vec3(5.0,3.22,2.55),night*(1.-groundMatch));
    sunRGB*=mix(vec3(1.1,1.04,1.),vec3(3.1,1.8,1.25),night);
    float value=dot(paint,vec3(.3,.6,.1));
    vec3 bounce=value*mix(vec3(.146,.24,.526),vec3(.062,.17,.338),night);
    vec3 blue=paint*vec3(.38,.51,.81);
    vec3 shade=mix(blue,blue*vec3(.32,.78,.92)+bounce,.72);
    vec3 golden=mix(vec3(1.53,1.44,.23),vec3(.17,.76,2.3),night);
    vec3 key=paint*vec3(.71,.50,.08)*(1.+golden*pool)*(.14+.86*pool);
    vec3 cool=mix(vec3(1.),vec3(.73,.95,1.11),night);
    vec3 low=paintShoulder(shade*skyRGB*cool);
    vec3 high=paintShoulder((mix(shade,blue,pool)*skyRGB+key*sunRGB)*cool);
    // Match the grass's transfer function at root level. This preserves the bark pigment.
    vec3 foot=paint*vec3(.66,.32,.17);
    low=mix(low,foot*ambient,groundMatch);
    high=mix(high,foot*(ambient+direct*.21),groundMatch);
    // The blue bounce of the shade can exceed the sun target in one channel.
    // Resolve that conflict only inside a projected pool, not everywhere.
    low=mix(low,min(low,high),pool*(1.-night)*.85);
    float wet=1.-.09*rain;
    low=min(low*wet,vec3(ceiling));
    high=min(high*wet,vec3(ceiling));
    // Solve shadow=0 and shadow=1 endpoints. Do not divide by a dark channel.
    diffuse=clamp((high-low)/max(direct,vec3(.001)),0.,1.);
    vec3 limit=low/max(ambient,vec3(.001));
    // Allow modest indirect spill on the warm edge when direct gain is low.
    diffuse=min(diffuse,limit*(1.+vec3(2.05,.58,.0)*pool));
    diffuse=min(diffuse,high/max(ambient+direct,vec3(.001)));
    indirect=max(vec3(0.),low-diffuse*ambient);
}

// Return linear GBuffer pigment. The game owns both the direct light
// and the indirect light at noon. No additive compensation in shade.
vec3 treePigment(vec3 c, vec3 outward, int kind, int role, float height,
                 float tip, float pool, vec3 sunDir, vec4 gain) {
    float value=dot(c,vec3(.27,.64,.09));
    if(role==0){
        vec3 wood=mix(vec3(value),c,.28)*gain.rgb;
        float soil=1.-smoothstep(.0,.60,height);
        if(kind==5) return wood*mix(vec3(1.),vec3(1.03,1.14,1.28),soil);
        return wood*mix(vec3(1.),vec3(.52,.66,.44),soil);
    }

    float facing=dot(outward,sunDir);
    float outside=.70+.23*smoothstep(-.7,.46,outward.y)+.12*tip;
    float transmit=max(0.,-facing)*tip*.12;
    float brightness=value*(outside+transmit)*(role==1?.68:1.)*gain.a;
    // Blend the strongest backlit tips into the local crown colour.
    // Keep the shaded body of the tree and the white snow untouched.
    if(kind!=5 && kind!=1 && kind!=3){
        float highlight=max(0.,brightness-.43);
        brightness-=highlight-highlight/(1.+1.85*highlight);
    }
    // The approved green on oak and fir. Other species keep the
    // distinction between lime, amber, blossom, frost and dry leaves.
    const vec3 shades[8]=vec3[8](
        vec3(.29,.39,.118),vec3(.242,.369,.135),vec3(.94,.215,.041),vec3(.242,.369,.135),
        vec3(.63,.31,.34),vec3(.49,.49,.49),vec3(.93,.64,.028),vec3(.184,.31,.11));
    const vec3 lights[8]=vec3[8](
        vec3(.46,.54,.14),vec3(.295,.47,.125),vec3(1.,.28,.044),vec3(.295,.47,.125),
        vec3(.85,.48,.445),vec3(.68,.68,.68),vec3(.97,.76,.036),vec3(.28,.414,.127));
    vec3 shadow=shades[kind],lit=lights[kind];
    // Pool variation changes the sunlit value. A dark patch must never
    // paint the sky-facing leader with the underside pigment.
    float exposure=smoothstep(-.82,.92,facing+.26*outward.y);
    return brightness*mix(shadow,lit*(.78+.22*pool),exposure);
}
