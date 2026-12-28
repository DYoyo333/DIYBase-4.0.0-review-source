#pragma once
/* Steam 38.2. Both the facility card and the actual start call 433d60.
   Its home-only branch (444690) compares the controller's cached site GUID
   to the community home. Do not change that cache or the world's site data. */
typedef struct {
    double x,y,z,c,s,w,h,d,offset[4];
} HomeCell;
typedef struct { double x,y; } HomePoint;
typedef struct {
    unsigned char *manager,*pc;
    uint32_t guid[4];
    unsigned n,points;
    HomeCell cells[128];
    HomePoint polygon[96];
} ActionArea;
static ActionArea area;
static volatile LONG area_thread;
static unsigned char (*original_at_home)(void *,unsigned char *);
static void *(*current_guid)(void *,void *);

static int home_contains(const ActionArea *a,double x,double y,double z) {
    int inside=0,level=0;
    for(unsigned i=0;i<a->n;i++){
        const HomeCell *b=a->cells+i;
        if(fabs(z-b->z)>b->d)continue;
        level=1;
        if(a->points)break;
        double u=(x-b->x)*b->c+(y-b->y)*b->s;
        double v=(y-b->y)*b->c-(x-b->x)*b->s;
        double dx=fmax(0,fabs(u)-b->w),dy=fmax(0,fabs(v)-b->h);
        if(dx<=b->offset[u>=0?0:2] && dy<=b->offset[v>=0?1:3] && dx*dx+dy*dy<=9000000)return 1;
    }
    if(!level||!a->points)return 0;
    /* Mirror Contour.contains including the 0.75 cm tolerance on edges. */
    for(unsigned i=0,j=a->points-1;i<a->points;j=i++){
        HomePoint p=a->polygon[j],q=a->polygon[i];
        double u=q.x-p.x,v=q.y-p.y;
        if((p.y>y)!=(q.y>y) && x<p.x+u*(y-p.y)/v)inside=!inside;
        double t=fmax(0,fmin(1,((x-p.x)*u+(y-p.y)*v)/fmax(.00001,u*u+v*v)));
        double dx=x-p.x-t*u,dy=y-p.y-t*v;
        if(dx*dx+dy*dy<=.5625)return 1;
    }
    return inside;
}
static unsigned char action_at_home(void *action,unsigned char *m) {
    if(original_at_home(action,m))return 1;
    if((LONG)GetCurrentThreadId()!=area_thread||!m||area.manager!=m)return 0;
    unsigned char *cc=pointer_at(m,OWNING_COMMUNITY);
    if(!cc||pointer_at(cc,0xb8)!=area.pc)return 0;
    unsigned char *pawn=pointer_at(area.pc,0x368);
    unsigned char *root=pawn?pointer_at(pawn,0x1b0):NULL;
    if(!root)return 0;
    float xyz[3];
    memcpy(xyz,root+0x170,sizeof xyz);
    if(!isfinite(xyz[0])||!isfinite(xyz[1])||!isfinite(xyz[2])||
       !home_contains(&area,xyz[0],xyz[1],xyz[2]))return 0;
    /* The same manager survives relocation. Resolve the live home every time. */
    uint32_t guid[4]={0};
    current_guid(m,guid);
    return !memcmp(guid,area.guid,sizeof guid);
}
static int bind_home_area(lua_State *L) {
    if(!area_thread)InterlockedCompareExchange(&area_thread,(LONG)GetCurrentThreadId(),0);
    if(!original_at_home||(LONG)GetCurrentThreadId()!=area_thread)return fail(L,"Home action binding unavailable");
    area.manager=NULL;
    if(lua_gettop(L)==0){lua_pushboolean(L,1);return 1;}
    unsigned char *m=object_argument(L,1),*pc=object_argument(L,2);
    size_t len=0;
    const char *data=luaL_checklstring(L,3,&len);
    if(!m||!pc||len<24)return fail(L,"Invalid home area");
    memcpy(area.guid,data,16);
    memcpy(&area.n,data+16,4);
    memcpy(&area.points,data+20,4);
    if(!area.n||area.n>128||area.points>96||(area.points&&area.points<3)||
       len!=24+area.n*sizeof(HomeCell)+area.points*sizeof(HomePoint))
        return fail(L,"Invalid home geometry");
    memcpy(area.cells,data+24,area.n*sizeof(HomeCell));
    memcpy(area.polygon,data+24+area.n*sizeof(HomeCell),area.points*sizeof(HomePoint));
    area.pc=pc;
    area.manager=m;
    lua_pushboolean(L,1);
    return 1;
}
static void install_home_action(unsigned char *im) {
    if(memcmp(im+0x444690,"\x48\x89\x5c\x24\x08\x57\x48\x83\xec\x40",10)||
       memcmp(im+0x4446e5,"\x0f\x10\x83\xf8\x09\x00\x00",7)||
       memcmp(im+0x433ded,"\xe9\x9e\x08\x01\x00",5)||
       memcmp(im+0x466a00,"\x48\x89\x5c\x24\x08\x57\x48\x83\xec\x20",10))return;
    current_guid=(void *(*)(void *,void *))(im+0x466a00);
    if(MH_CreateHook(im+0x444690,action_at_home,(void **)&original_at_home)!=MH_OK)
        original_at_home=NULL;
}
