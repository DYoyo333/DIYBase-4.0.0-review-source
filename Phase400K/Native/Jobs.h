/* Steam build checked by game_image. TaskPoint starts with a TaggedTaskRecord,
   followed by slot FName, occupant, and retirement flag. No raw pointers cross
   a tick. Check the entire association before changing either copy. */
typedef void (*SlotTaskAction)(void *);
static int jobs(lua_State *L) {
    enum { TAG=48, POINT=72, POSE=20, BYTES=24, LIMIT=256 };
    unsigned char *image=game_image(), *manager=object_argument(L,1);
    unsigned char *slot=object_argument(L,2), *tasks=object_argument(L,3);
    if (!image || !manager || !slot || !tasks ||
        memcmp(image+0x2a4894,"\x4c\x89\x42\x30",4) ||
        pointer_at(slot,ACTOR_FACILITY_MANAGER)!=manager)
        return fail(L,"Unsupported facility jobs");
    Array tags,points;
    memcpy(&tags,slot+0x508,sizeof tags);
    memcpy(&points,tasks+0x38,sizeof points);
    int start=(int)uint_at(tasks,0x48);
    if (tags.count<=0 || tags.count>LIMIT || tags.count>tags.max || !tags.data ||
        points.count<start || start<0 || points.count>16384 || points.count>points.max ||
        (points.count && !points.data)) return fail(L,"Unknown task array");
    unsigned char *pairs[LIMIT]={0};
    int n=0,busy=0;
    for(int j=start;j<points.count;j++) {
        unsigned char *p=points.data+j*POINT;
        if(p[64] || memcmp(p+48,slot+ACTOR_SLOT_ID,8)) continue;
        int i=0;
        for(;i<tags.count;i++) if(!memcmp(p,tags.data+i*TAG,16)) break;
        if(i==tags.count) continue;
        if(pairs[i] || memcmp(p+POSE,tags.data+i*TAG+POSE,BYTES))
            return fail(L,"Ambiguous or stale task");
        pairs[i]=p;
        n++;
        if(uint_at(p,56)!=UINT32_MAX) busy=1;
    }
    if(!n) return 0;
    if(n!=tags.count) return fail(L,"Incomplete task registration");
    size_t len=n*TAG;
    if(lua_gettop(L)==3) {
        lua_pushlstring(L,(const char*)tags.data,len);
        lua_pushboolean(L,busy);
        return 2;
    }
    size_t a=0,b=0;
    const char *before=lua_tolstring(L,4,&a), *after=lua_tolstring(L,5,&b);
    if(!before || !after || a!=len || b!=len || memcmp(before,tags.data,len))
        return fail(L,"Task changed during move");
    for(int i=0;i<n;i++) {
        if(memcmp(before+i*TAG,after+i*TAG,16)) return fail(L,"Changed task ID");
        float pose[6];
        memcpy(pose,after+i*TAG+POSE,BYTES);
        for(int k=0;k<6;k++) if(!isfinite(pose[k]) || fabsf(pose[k])>=1e7f)
            return fail(L,"Invalid task pose");
    }
    /* Use the game's paired slot task operations. Withdrawal notifies the
       occupant's AI, and has no effect on the facility's construction state.
       Only a manual move of a previously occupied, fully enabled slot opts in. */
    SlotTaskAction resume=NULL;
    if(busy) {
        if(!lua_toboolean(L,6) ||
            memcmp(image+0x461880,"\x48\x89\x5c\x24\x10\x57\x48\x83\xec\x20",10) ||
            memcmp(image+0x4633e0,"\x48\x89\x5c\x24\x10\x57\x48\x83\xec\x20",10) ||
            memcmp(image+0x461906,"\xe8\x25\x12\xe4\xff",5) ||
            memcmp(image+0x463466,"\xe8\x95\x03\xe4\xff",5) ||
            memcmp(image+0x2a2bb3,"\x41\x8b\x54\xce\x38\x41\xc7\x44\xce\x38",10) ||
            memcmp(image+0x2a3876,"\x41\xc6\x44\xce\x40\x00",6))
            return fail(L,"Cannot release occupied facility tasks");
        resume=(SlotTaskAction)(image+0x4633e0);
        ((SlotTaskAction)(image+0x461880))(slot);
        int ready=pointer_at(slot,0x508)==tags.data && uint_at(slot,0x510)==(uint32_t)n &&
                  pointer_at(tasks,0x38)==points.data && uint_at(tasks,0x40)==(uint32_t)points.count &&
                  !memcmp(before,tags.data,len);
        for(int i=0;ready && i<n;i++){
            unsigned char *p=pairs[i];
            ready=p[64] && uint_at(p,56)==UINT32_MAX &&
                  !memcmp(p,before+i*TAG,16) && !memcmp(p+48,slot+ACTOR_SLOT_ID,8);
        }
        if(!ready) {
            resume(slot);
            return fail(L,"居民岗位未能正常释放，草稿已保留");
        }
    }
    for(int i=0;i<n;i++) {
        int pos=i*TAG+POSE;
        memcpy(tags.data+pos,after+pos,BYTES);
        memcpy(pairs[i]+POSE,after+pos,BYTES);
    }
    if(resume) resume(slot);
    lua_pushboolean(L,1);
    return 1;
}
