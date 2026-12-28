#pragma once
/* The Steam 38.2 manager accumulates game seconds here. Only scale the
   positive delta observed on the same live task. Leave expiry, completion,
   inventory, timers for all other activities and game pause to the engine. */
enum { CURRENT_ACTIONS=0x23000, ACTION_SECONDS=0x23400 };
_Static_assert(CURRENT_ACTIONS+ACTION_COUNT*8<=ACTION_SECONDS,"timer layout");
static float advance_work(float current,float previous,int rate) {
    float dt=current-previous;
    if(!isfinite(current)||!isfinite(previous)||previous<0||dt<=0||dt>1.f||
       rate<25||rate>1000||rate==100)return current;
    return previous+dt*(rate/100.f);
}
static int work_clock(lua_State *L){
    unsigned char *m=object_argument(L,1);
    unsigned slot=(unsigned)luaL_checkinteger(L,2),cls=(unsigned)luaL_checkinteger(L,3);
    if(!m||!slot||!cls||!action_layout_supported(game_image()))return 0;
    unsigned n=uint_at(m,HOME_RECORD_COUNT);
    if(n>HOME_RECORD_CAPACITY)return 0;
    for(unsigned i=0;i<n+extra_count(m);i++){
        unsigned char *rec=record_at(m,i),*res=pointer_at(rec,0);
        if(!res||res==unused_slot||uint_at(res,8)!=slot)continue;
        unsigned idx=uint_at(rec,RECORD_FACILITY);
        unsigned _ac = is_bank_owner(m) ? ACTION_COUNT_EXT : ACTION_COUNT_NATIVE;
        unsigned _ctx_off = is_bank_owner(m) ? ACTION_CONTEXTS_EXT : ACTION_CONTEXTS_NATIVE;
        unsigned _cur_off = is_bank_owner(m) ? OFF_CURRENT_ACTIONS : 0x1e280;
        unsigned _sec_off = is_bank_owner(m) ? OFF_ACTION_SECONDS : 0x1e380;
        unsigned _defs_off = is_bank_owner(m) ? OFF_FACILITY_DEFS : 0x1e580;
        if(!idx||idx>=_ac)return 0;
        unsigned char *ctx=m+_ctx_off+idx*ACTION_STRIDE;
        unsigned char *action=pointer_at(m,_cur_off+idx*8);
        unsigned char *def=pointer_at(m,_defs_off+idx*8);
        if(!action||!def||pointer_at(ctx,0)!=m||pointer_at(ctx,16)!=rec||
           !pointer_at(def,16)||uint_at(pointer_at(def,16),24)!=cls)return 0;
        unsigned char *seconds=m+_sec_off+idx*4;
        float current;
        memcpy(&current,seconds,sizeof current);
        if(!isfinite(current)||current<0)return 0;
        if((uintptr_t)action==(uintptr_t)lua_tointeger(L,4) && lua_tointeger(L,5)==idx){
            float adjusted=advance_work(current,(float)lua_tonumber(L,6),(int)lua_tointeger(L,7));
            if(adjusted!=current){current=adjusted;memcpy(seconds,&current,sizeof current);}
        }
        lua_pushinteger(L,(lua_Integer)(uintptr_t)action);
        lua_pushinteger(L,idx);
        lua_pushnumber(L,current);
        return 3;
    }
    return 0;
}
