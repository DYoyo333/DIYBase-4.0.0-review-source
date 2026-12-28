#pragma once
static int auto_key(lua_State *L){
    HWND h=GetForegroundWindow();
    DWORD pid=0;
    if(!h || GetWindowThreadProcessId(h,&pid)!=GetCurrentThreadId() || pid!=GetCurrentProcessId())return 0;
    lua_pushboolean(L,(GetKeyState(VK_MENU)&GetKeyState('A')&0x8000)!=0);
    return 1;
}

/* Use the same per-movie texture registry as the host's action buttons.
   Tokens expire with the movie. No reference to the movie is retained. */
static int art_token(lua_State *L){
    unsigned char *image=game_image(), *movie=object_argument(L,1);
    if(!image||!movie||!pointer_at(movie,0x28)||
       memcmp(image+0x73e800,"\x40\x53\x48\x83\xec\x20\x48\x8b\x49\x28",10)||
       memcmp(image+0x29b5900,"\x48\x89\x5c\x24\x18\x55\x48\x83\xec\x40",10))return 0;
    Array registry;
    memcpy(&registry,pointer_at(movie,0x28)+0xd0,sizeof registry);
    if(registry.count<0 || registry.count>registry.max || registry.max>100000 ||
       (registry.max>0 && !registry.data) || (!registry.max && registry.data))return 0;
    if(!registry.count && !lua_toboolean(L,3))return 0;
    const char *path=luaL_checkstring(L,2);
    wchar_t buf[384];
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path,-1,buf,384);
    if(n<12||strncmp(path,"/Game/",6))return 0;
    GameString input={buf,n,n}, token;
    _Alignas(16) unsigned char value[56]={0};
    typedef void *(*GetToken)(void*,void*,const GameString*);
    ((GetToken)(image+0x73e800))(movie,value,&input);
    memcpy(&token,value+16,sizeof token);
    char text[16]={0};
    int len=token.data&&token.count>1&&token.count<=token.capacity&&token.count<=16?
        WideCharToMultiByte(CP_UTF8,0,token.data,token.count,text,16,NULL,NULL):0;
    if(token.data)((FreeGameMemory)(image+0x10ab810))(token.data);
    /* The empty FText constructor retains the engine's rooted singleton. */
    unsigned char *shared=pointer_at(value,40);
    if(shared && uint_at(shared,8)>1)InterlockedDecrement((LONG*)(shared+8));
    if(!len||!text[0]||strspn(text,"0123456789")!=strlen(text))return 0;
    lua_pushstring(L,text);
    return 1;
}

/* Steam 16535856's normal facility-action branch only. Never fall through
   to installing/removing a mod. Record and action are resolved anew on the
   game thread and the native dispatcher owns costs, checks and results. */
static int production(lua_State *L){
    unsigned char *image=game_image(), *m=object_argument(L,1), *action=object_argument(L,4);
    unsigned slot=(unsigned)luaL_checkinteger(L,2), name=(unsigned)luaL_checkinteger(L,5);
    const char *label=luaL_checkstring(L,3);
    wchar_t key[48];
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,label,-1,key,48);
    if(!action_layout_supported(image)||!m||!action||!slot||!name||n<=1||
       memcmp(image+0x47e736,"\xe8\x85\x30\xfe\xff",5)||
       memcmp(image+0x47e7ae,"\xe8\x4d\x89\xfd\xff",5)||
       memcmp(image+0x47e7d8,"\xe8\x93\x4a\xfe\xff",5)||
       memcmp(image+0x47e7e4,"\xe8\x27\x82\xff\xff",5))return fail(L,"unsupported");
    int id=(int)uint_at(action,12);
    if(id<=0 || !(uint_at(action,8)&0x10) || uint_at(action,24)!=name ||
        (lua_isinteger(L,6)&&id!=lua_tointeger(L,6)))return fail(L,"recipe changed");
    unsigned count=uint_at(m,HOME_RECORD_COUNT);
    if(count>HOME_RECORD_CAPACITY)return fail(L,"invalid manager");
    for(unsigned i=0;i<count+extra_count(m);i++){
        unsigned char *rec=record_at(m,i),*res=pointer_at(rec,0);
        if(!res||res==unused_slot||uint_at(res,8)!=slot)continue;
        GameString ui;
        memcpy(&ui,res+16,sizeof ui);
        if(!ui.data||ui.count!=n||ui.capacity<n||memcmp(ui.data,key,n*sizeof(wchar_t)))continue;
        unsigned idx=uint_at(rec,RECORD_FACILITY);
        unsigned _ac = is_bank_owner(m) ? ACTION_COUNT_EXT : ACTION_COUNT_NATIVE;
        unsigned _defs = is_bank_owner(m) ? OFF_FACILITY_DEFS : 0x1e580;
        unsigned _cur = is_bank_owner(m) ? OFF_CURRENT_ACTIONS : 0x1e280;
        unsigned _ctx = is_bank_owner(m) ? ACTION_CONTEXTS_EXT : ACTION_CONTEXTS_NATIVE;
        if(!idx||idx>=_ac)break;
        unsigned char *def=pointer_at(m,_defs+idx*8);
        if(!def)break;
        /* The dispatcher's boolean means "matched", even on an unaffordable
           action. Run the original start predicate against a temporary copy
           before dispatch. Never cancel an in-flight task or alias its owner. */
        unsigned char *vt=pointer_at(action,0);
        if(!vt || pointer_at(vt,0x200)!=image+0x431d10 ||
           memcmp(image+0x44b8a3,"\xff\x90\x00\x02\x00\x00",6))return fail(L,"unsupported action");
        if(!lua_toboolean(L,7)){lua_pushboolean(L,1);return 1;}
        if(pointer_at(m,_cur+idx*8)){lua_pushliteral(L,"busy");return 1;}
        _Alignas(16) unsigned char check[ACTION_STRIDE];
        memcpy(check,m+_ctx+idx*ACTION_STRIDE,sizeof check);
        memcpy(check,&m,8);
        memcpy(check+8,&def,8);
        memcpy(check+16,&rec,8);
        check[0x2c]=check[0x2e]=0;
        check[0x2f]=2;
        typedef unsigned char (*CanStart)(void*,void*);
        if(!((CanStart)(image+0x431d10))(action,check))return fail(L,"requirements");
        unsigned char atSlot=0,matched=0;
        struct {void *manager,*record; unsigned char *at; unsigned char **definition; int *action;} job={m,rec,&atSlot,&def,&id};
        typedef void (*Scope)(void*);
        typedef unsigned char (*Dispatch)(void*,unsigned char*);
        ((Scope)(image+0x4617c0))(m);
        unsigned char accepted=((Dispatch)(image+0x457100))(&job,&matched);
        ((Scope)(image+0x463270))(m);
        if(!matched||!accepted)return fail(L,"unavailable");
        ((Scope)(image+0x476a10))(m);
        lua_pushboolean(L,1);
        return 1;
    }
    return fail(L,"facility changed");
}
