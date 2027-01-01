// One 64 px mask per species in the previously empty bottom strip of the leaf atlas.
// The leaves fall from the largest leaf groups of the seeded tree that stands there.
static int fall_family(const char *model) {
    switch(remaster_variety_kind(model)){
        case TREEGEN_OAK: case TREEGEN_SLIM: return 0;
        case TREEGEN_BIRCH: return 1;
        case TREEGEN_PINE: return 2;
        default: return -1;  // (snow and coloured trees have no mask of their own)
    }
}
static const char *const fall_names[]={"fall_oak","fall_birch","fall_pine"};
enum { FALL_MAX=768 };
static struct {
    int amount;
    unsigned count[3];
    float world[3][FALL_MAX][16];
} fall;

static float fall_rand(uint32_t *seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return (*seed >> 8) * (1.f/16777216.f);
}

// Deterministic slots use the field clock. Both camera passes reuse the
// same matrices. No simulation state or game entities survive area travel.
static void fall_prepare(void) {
    memset(fall.count,0,sizeof fall.count);
    if (!fall.amount) return;
    const RemasterVegetation *scene=&veg_frame[VEG_TREE];
    RemasterTreeSource sources[96];
    size_t n=remaster_tree_nearby(scene->eye,42,sources,96);
    float clock=scene->time[0], flow=scene->wind[3];
    float dx=cosf(flow), dz=sinf(flow);
    unsigned total=0;
    for(size_t i=0;i<n && total<FALL_MAX;i++){
        RemasterTreeSource *root=sources+i;
        int family=fall_family(root->model);
        if(family<0) continue;
        float *m=root->world;
        const TreegenResult *tree=seeded_at(root->model,m);
        if(!tree || !tree->crowns) continue;
        unsigned slots=((tree->age>.75?24:tree->age>.3?11:5)*fall.amount+50)/100;
        for(unsigned j=0;j<slots && total<FALL_MAX;j++){
            uint32_t seed=(uint32_t)root->id ^ (uint32_t)(root->id>>32) ^ (j*2654435761u);
            float period=8.f+fall_rand(&seed)*6.f;
            float age=clock/period+fall_rand(&seed);
            seed^=(uint32_t)age*2246822519u;
            age-=floorf(age);
            float u=fminf(1,age*1.12f), pick=fall_rand(&seed);
            unsigned k=(unsigned)(pick*tree->crowns);
            const float *c=tree->crown[k<tree->crowns ? k : tree->crowns-1];
            float a=c[0]+(.8f*fall_rand(&seed)-.4f)*c[3];
            float b=c[1]-.55f*c[3];
            float d=c[2]+(.8f*fall_rand(&seed)-.4f)*c[3];
            float x=m[12]+m[0]*a+m[4]*b+m[8]*d;
            float y=m[13]+m[1]*a+m[5]*b+m[9]*d;
            float z=m[14]+m[2]*a+m[6]*b+m[10]*d;
            float drift=5.f+12.f*fall_rand(&seed), phase=6.2831853f*fall_rand(&seed);
            float flutter=.68f*sinf(phase+u*21.f)*sinf(3.141593f*u);
            x+=dx*drift*u-dz*flutter;
            z+=dz*drift*u+dx*flutter;
            float floor_y,normal[3];
            if(!remaster_tree_ground(x,z,&floor_y,normal) || y<=floor_y+.3f) continue;
            y+=(floor_y+.034f-y)*u;
            float dist=sqrtf((x-scene->eye[0])*(x-scene->eye[0])+(z-scene->eye[2])*(z-scene->eye[2]));
            if(dist>34) continue;
            float size=(.11f+.09f*fall_rand(&seed))*fminf(1.f,(34.f-dist)*.2f);
            size*=fminf(1.f,20.f*fminf(age,1.f-age));
            float theta=phase+u*14.f, tilt=1.5707963f+cosf(theta*2.3f)*1.3f*fminf(1,(1-u)*10);
            float cs=cosf(theta),sn=sinf(theta),ct=cosf(tilt),st=sinf(tilt);
            float *q=fall.world[family][fall.count[family]++];
            float matrix[16]={size*cs,0,size*sn,0,-size*sn*st,size*ct,size*cs*st,0,
                              -size*sn*ct,-size*st,size*cs*ct,0,x,y,z,1};
            memcpy(q,matrix,sizeof matrix);
            ++total;
        }
    }
    for(int j=0;j<3;j++) if(fall.count[j]){
        VegModel *m=veg_model(VEG_TREE,fall_names[j]);
        if(!m || !veg_upload(m,0)) fall.count[j]=0;
    }
    if(veg_trace && remaster_frame_id%60==0)
        LOG("[remaster] airborne/settling leaves %u/%u/%u\n",fall.count[0],fall.count[1],fall.count[2]);
}

