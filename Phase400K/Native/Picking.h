/* Immutable, packed Lua numbers only. No engine pointers survive a scan. */
static int pick_boxes(lua_State *L) {
    size_t bytes;
    const char *blob=luaL_checklstring(L,1,&bytes);
    double ray[6], box[15];
    if (bytes%sizeof(box)) return luaL_error(L,"invalid selection bounds");
    for (int j=0;j<6;j++) ray[j]=luaL_checknumber(L,j+2);
    int out=0;
    lua_newtable(L);
    for (size_t i=0;i<bytes/sizeof(box);i++) {
        memcpy(box,blob+i*sizeof(box),sizeof(box));
        const double x=ray[0]-box[0], y=ray[1]-box[1], z=ray[2]-box[2];
        double nearHit=0,farHit=18000;
        int k;
        for(k=0;k<3;k++){
            const double *axis=box+6+3*k;
            double p=x*axis[0]+y*axis[1]+z*axis[2];
            double d=ray[3]*axis[0]+ray[4]*axis[1]+ray[5]*axis[2];
            double h=box[3+k];
            if(fabs(d)<.00001) {
                if(fabs(p)>h) break;
                continue;
            }
            double a=(-h-p)/d,b=(h-p)/d;
            if(a>b){double t=a;a=b;b=t;}
            if(a>nearHit)nearHit=a;
            if(b<farHit)farHit=b;
            if(nearHit>farHit)break;
        }
        if(k==3){
            lua_pushinteger(L,(lua_Integer)i+1);
            lua_rawseti(L,-2,++out);
            lua_pushnumber(L,nearHit==0?farHit:nearHit);
            lua_rawseti(L,-2,++out);
        }
    }
    return 1;
}
