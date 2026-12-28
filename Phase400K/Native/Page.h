#include <bcrypt.h>
/* Identify the exact ABC program, including any third-party extensions. */
static int movie_digest(lua_State *L){
    size_t len=0;
    const char *data=lua_tolstring(L,1,&len);
    BCRYPT_ALG_HANDLE alg=NULL;
    if(!data || len>10000000 || BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,NULL,0)<0)return 0;
    unsigned char digest[32];
    BCRYPT_HASH_HANDLE hash=NULL;
    NTSTATUS status=BCryptCreateHash(alg,&hash,NULL,0,NULL,0,0);
    if(status>=0)status=BCryptHashData(hash,(PUCHAR)data,(ULONG)len,0);
    if(status>=0)status=BCryptFinishHash(hash,digest,sizeof(digest),0);
    if(hash)BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg,0);
    if(status<0)return 0;
    lua_pushlstring(L,(const char*)digest,sizeof(digest));
    return 1;
}
/* Steam 38.2 UIggyPlayer. Only operate on the resident, single-use bulk
   buffer on the game thread before Iggy takes ownership. Never retain it. */
static int page_source(lua_State *L){
    unsigned char *asset=object_argument(L,1);
    void *type=object_argument(L,2);
    HMODULE ue=GetModuleHandleW(L"UE4SS.dll");
    if(!asset||!type||!ue||!game_image()||pointer_at(asset,0x10)!=type)return fail(L,"unsupported player");
    int (*size)(void*)=(void*)GetProcAddress(ue,"?GetStructureSize@UStruct@Unreal@RC@@QEBAHXZ");
    if(!size || size(type)!=0xe0)return fail(L,"unexpected Iggy class size");
    if(uint_at(asset,0xc8)!=0)return fail(L,"movie already initialized");
    unsigned char *data=pointer_at(asset,0x48);
    unsigned int count=uint_at(asset,0x34);
    if(!data || count<1000000 || count>10000000 || uint_at(asset,0x30)!=0x48 ||
        uint_at(asset,0x40)!=count || uint_at(asset,0x50)!=1)return fail(L,"movie not resident");
    if(memcmp(data,"Ig\x0a\xed\x00\x09\x00\x00",8))return fail(L,"unexpected movie header");
    if(lua_gettop(L)==2){
        lua_pushlstring(L,(const char*)data,count);
        return 1;
    }
    size_t oldsz=0,newsz=0;
    const char *old=lua_tolstring(L,3,&oldsz);
    const char *next=lua_tolstring(L,4,&newsz);
    if(!old || !next || oldsz!=count || newsz<=count || newsz>count+65536 ||
        (newsz-count)%8 || memcmp(old,data,count) || memcmp(next,data,32))
        return fail(L,"movie changed or invalid extension");
    size_t (*alloc_size)(void*)=(void*)GetProcAddress(ue,"?GetAllocSize@FMemory@Unreal@RC@@SA_KPEAX@Z");
    if(!alloc_size)return fail(L,"engine memory service unavailable");
    size_t capacity=alloc_size(data);
    /* The plugin may already have retained this pointer. Never move it. */
    if(capacity<newsz)return fail(L,"insufficient movie buffer capacity");
    memcpy(data,next,newsz);
    uint32_t length=(uint32_t)newsz;
    memcpy(asset+0x34,&length,4);
    memcpy(asset+0x40,&length,4);
    lua_pushinteger(L,(lua_Integer)capacity);
    return 1;
}
