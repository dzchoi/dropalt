/* Exercise the host interface using only the public Lua and ROM headers. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lua.h"
#include "lauxlib.h"
#include "lrom.h"

typedef struct {
    lua_State *state;
    unsigned char *bytes;
    size_t size, calls;
    int result;
} Output;

static int writer(lua_State *L, const void *bytes, size_t size, void *data)
{
    Output *out = data;
    assert(L == out->state);
    out->calls++;
    if (out->result) return out->result;
    unsigned char *buffer = realloc(out->bytes,out->size+size);
    assert(buffer);
    out->bytes = buffer;
    memcpy(out->bytes+out->size,bytes,size);
    out->size += size;
    return 0;
}

static int cfunction(lua_State *L)
{
    (void)L;
    return 0;
}

int main(void)
{
    lua_State *L = luaL_newstate();
    assert(L);
    Output out = { .state = L };
    uint32_t image_base = SLOT0_OFFSET;
    assert(luaR_dump(L,image_base,123,writer,&out) == LUA_ERRRUN);
    assert(lua_gettop(L) == 0 && !out.calls);
    lua_pushcfunction(L,cfunction);
    assert(luaR_dump(L,image_base,123,writer,&out) == LUA_ERRRUN);
    assert(lua_gettop(L) == 1 && !out.calls);
    lua_pop(L,1);

    const char source[] = "local value=42; return function() return value end";
    assert(luaL_loadbuffer(L,source,sizeof(source)-1,"=dump") == LUA_OK);
    const void *closure = lua_topointer(L,-1);
    assert(luaR_dump(L,image_base,123,writer,&out) == LUA_OK);
    assert(lua_gettop(L) == 1 && lua_topointer(L,-1) == closure);
    assert(out.calls && out.size > RIOTBOOT_HDR_LEN);
    const luaR_Header *header = (const luaR_Header *)out.bytes;
    assert(header->magic_number == LUA_ROM_RIOT_MAGIC && header->abi == LUA_ROM_ABI);
    assert(header->root == image_base + RIOTBOOT_HDR_LEN && header->version == 123);
    assert(header->start_addr == out.size-RIOTBOOT_HDR_LEN);

    /* The exporter must propagate writer errors and leave the closure usable. */
    Output failure = { .state = L, .result = 73 };
    assert(luaR_dump(L,image_base,123,writer,&failure) == failure.result);
    assert(failure.calls && !failure.bytes && !failure.size);
    assert(lua_gettop(L) == 1 && lua_topointer(L,-1) == closure);
    Output retry = { .state = L };
    assert(luaR_dump(L,image_base,123,writer,&retry) == LUA_OK);
    assert(retry.size == out.size && memcmp(retry.bytes,out.bytes,out.size) == 0);

    Output invalid = { .state = L };
    assert(luaR_dump(L,UINT32_MAX-RIOTBOOT_HDR_LEN+1,123,writer,&invalid) == LUA_ERRRUN);
    assert(luaR_dump(L,image_base+1,123,writer,&invalid) == LUA_ERRRUN);
    assert(luaR_dump(L,UINT32_MAX-3,123,writer,&invalid) == LUA_ERRRUN);
    assert(!invalid.calls && !invalid.bytes);
    assert(lua_gettop(L) == 1 && lua_topointer(L,-1) == closure);
    /* An aligned header that fits can still leave too little payload space. */
    assert(luaR_dump(L,(UINT32_MAX-RIOTBOOT_HDR_LEN) & ~UINT32_C(3),123,
                     writer,&invalid) == LUA_ERRMEM);
    Output zero = { .state = L };
    assert(luaR_dump(L,0,123,writer,&zero) == LUA_OK);
    assert(((const luaR_Header *)zero.bytes)->root == RIOTBOOT_HDR_LEN);
    free(zero.bytes);
    free(out.bytes);
    free(retry.bytes);
    lua_close(L);
    puts("ROM dump: writer output, error propagation, stack preservation and retry passed");
}
