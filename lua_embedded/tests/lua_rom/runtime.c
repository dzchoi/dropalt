/* Native-layout fixture exercises the production collector/string/loader paths.
 * The target ABI assertions in lrom.c are disabled only for this host test;
 * the firmware build checks them against the real ARM compiler. */
#define _GNU_SOURCE
#define LUA_CORE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
#include "lobject.h"
#include "lstate.h"
#include "lstring.h"
#include "lrom.h"
#include "checksum/fletcher32.h"

static unsigned char *memory;
/* The metadata occupies the reserved RIOT header, before payload objects. */
static size_t used = RIOTBOOT_HDR_LEN, live_bytes;
static uint32_t strings[1024];
static size_t ns;
static uint32_t seed;

static void *allocate(size_t n) {
    void *p;
    used = (used + 7) & ~(size_t)7;
    assert(used + n < 1024*1024);
    p = memory + used;
    used += n;
    return p;
}

static TString *copystring(TString *s) {
    TString *copy;
    if (!s) return NULL;
    for (size_t i = 0; i < ns; i++) {
        TString *other = (TString *)(uintptr_t)strings[i];
        if (tsslen(other) == tsslen(s) && !memcmp(getstr(other),getstr(s),tsslen(s)))
            return other;
    }
    copy = allocate(sizelstring(tsslen(s)));
    *copy = *s;
    memcpy(getstr(copy),getstr(s),tsslen(s)+1);
    copy->next = NULL;
    copy->marked = 20;
    copy->hash = luaS_hash(getstr(copy),tsslen(s),seed);
    if (copy->tt == LUA_TLNGSTR) copy->extra = 1;
    else copy->u.hnext = NULL;
    assert(ns < 1024);
    strings[ns++] = (uintptr_t)copy;
    return copy;
}

static Proto *copyproto(Proto *p) {
    Proto *copy = allocate(sizeof(*copy));
    *copy = *p;
    copy->marked = 20;
    copy->next = copy->gclist = NULL;
    copy->cache = NULL;
#define COPY_ARRAY(field,count) do { \
    copy->field = p->count ? allocate(p->count * sizeof(*p->field)) : NULL; \
    if (p->count) memcpy(copy->field,p->field,p->count * sizeof(*p->field)); \
} while (0)
    COPY_ARRAY(k,sizek); COPY_ARRAY(code,sizecode); COPY_ARRAY(p,sizep);
    COPY_ARRAY(lineinfo,sizelineinfo); COPY_ARRAY(locvars,sizelocvars);
    COPY_ARRAY(upvalues,sizeupvalues);
#undef COPY_ARRAY
    copy->source = copystring(p->source);
    for (int i = 0; i < p->sizek; i++)
        if (ttisstring(&p->k[i])) setsvalue(((lua_State *)NULL),&copy->k[i],copystring(tsvalue(&p->k[i])));
    for (int i = 0; i < p->sizeupvalues; i++) copy->upvalues[i].name = copystring(p->upvalues[i].name);
    for (int i = 0; i < p->sizelocvars; i++) copy->locvars[i].varname = copystring(p->locvars[i].varname);
    for (int i = 0; i < p->sizep; i++) copy->p[i] = copyproto(p->p[i]);
    return copy;
}

static void *allocator(void *ud, void *p, size_t old, size_t n) {
    (void)ud;
    if (!p) old = 0;
    if (!n) { live_bytes -= old; free(p); return NULL; }
    void *res = realloc(p,n);
    if (res) live_bytes = live_bytes - old + n;
    return res;
}

static unsigned char bytecode[8192];
static size_t bytecode_size;
static int writer(lua_State *L, const void *data, size_t size, void *ud) {
    (void)L; (void)ud;
    assert(bytecode_size + size <= sizeof(bytecode));
    memcpy(bytecode + bytecode_size,data,size);
    bytecode_size += size;
    return 0;
}

static void run(lua_State *L, const char *s) {
    int status = luaL_loadbuffer(L,s,strlen(s),"=test");
    if (!status) {
        bytecode_size = 0;
        assert(lua_dump(L,writer,NULL,0)==0);
        lua_pop(L,1);
        status = luaL_loadbufferx(L,(const char *)bytecode,bytecode_size,"=repl","b");
    }
    if (!status) status = lua_pcall(L,0,0,0);
    if (status) fprintf(stderr,"%s\n",lua_tostring(L,-1));
    assert(status == LUA_OK);
}

int main(void) {
    const char *source =
        "local n = 0; local long = 'abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789'; "
        "local t = { ['a\\0b'] = 9, [long] = 42 }; "
        "local mt = { __index = function() return 17 end }; "
        "setmetatable(t, mt); "
        "return { t=t, long=long, bump=function() n=n+1; return n end, "
        "peek=function() return n end, make=function() return function() return n end end, "
        "oom='not enough memory', keyword='while' }";
    lua_State *L = lua_newstate(allocator,NULL);
    assert(L);
    assert(luaL_loadbuffer(L,source,strlen(source),"=rom") == 0);
    memory = mmap(NULL,1024*1024,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_32BIT,-1,0);
    assert(memory != MAP_FAILED && (uintptr_t)memory < UINT32_MAX - 1024*1024);
    Proto *root = copyproto(getproto(L->top-1));
    lua_close(L);
    assert(live_bytes == 0);
    luaR_Header *image_header = (luaR_Header *)memory;
    image_header->magic_number=LUA_ROM_RIOT_MAGIC; image_header->abi=LUA_ROM_ABI;
    image_header->root=(uintptr_t)root;
    image_header->nbuckets=1; /* force collisions and exercise entire immutable chains */
    uint32_t *buckets=allocate(4);
    image_header->buckets=(uintptr_t)buckets;
    image_header->start_addr=used-RIOTBOOT_HDR_LEN;
    image_header->chksum=seed=fletcher32((const uint16_t *)memory,6);
    for (size_t i=0;i<ns;i++) {
        TString *s=(TString *)(uintptr_t)strings[i];
        s->hash=luaS_hash(getstr(s),tsslen(s),seed);
        if (s->tt == LUA_TSHRSTR) { s->u.hnext=(TString *)(uintptr_t)*buckets; *buckets=(uintptr_t)s; }
    }
    assert(image_header->root == (uintptr_t)memory+RIOTBOOT_HDR_LEN);  /* first payload record, with offset zero */
    image_header->abi--;
    assert(!luaR_bind(image_header,used-RIOTBOOT_HDR_LEN));
    assert(luaR_header == NULL);  /* a failed first bind publishes nothing */
    image_header->abi++;
    assert(luaR_bind(image_header,used-RIOTBOOT_HDR_LEN));
    assert(!luaR_bind(image_header,used-RIOTBOOT_HDR_LEN-1));
    image_header->chksum++;
    assert(!luaR_bind(image_header,used-RIOTBOOT_HDR_LEN));
    image_header->chksum--;
    image_header->root += 4;
    assert(!luaR_bind(image_header,used-RIOTBOOT_HDR_LEN));
    image_header->root -= 4;
    image_header->magic_number ^= 1;
    assert(!luaR_bind(image_header,used-RIOTBOOT_HDR_LEN));
    image_header->magic_number ^= 1;
    /* The bucket descriptor must remain inside the readable payload. */
    uint32_t bucket_address=image_header->buckets;
    image_header->buckets=(uintptr_t)memory;  /* below the payload: subtraction wraps */
    assert(!luaR_bind(image_header,used-RIOTBOOT_HDR_LEN));
    image_header->buckets=bucket_address;
    image_header->nbuckets=2;
    assert(!luaR_bind(image_header,used-RIOTBOOT_HDR_LEN)); image_header->nbuckets=1;

    /* Bootstrap validation trusts the exporter for object graph correctness. */
    lu_byte old_stack=root->maxstacksize;
    root->maxstacksize=0;
    assert(luaR_bind(image_header,used-RIOTBOOT_HDR_LEN));
    root->maxstacksize=old_stack;
    assert(mprotect(memory,1024*1024,PROT_READ)==0);
    assert(!luaR_bind(image_header,used-RIOTBOOT_HDR_LEN-1));
    assert(luaR_header == image_header);  /* failed binding preserves the bound header */
    for (int cycle=0;cycle<4;cycle++) {
        L=lua_newstate(allocator,NULL); assert(L);
        assert(G(L)->seed==seed);
        luaL_requiref(L,"_G",luaopen_base,1); lua_pop(L,1);
        luaL_requiref(L,"string",luaopen_string,1); lua_pop(L,1);
        assert(luaR_load(L)==0);
        assert(lua_pcall(L,0,1,0)==0); lua_setglobal(L,"r");
        run(L,"assert(r.bump()==1); assert(r.peek()==1); "
              "assert(r.make()()==1); assert(r.t['a'..string.char(0)..'b']==9); "
              "assert(r.t.missing==17); "
              "local k=string.sub('X'..r.long,2); assert(k==r.long); "
              "assert(r.t[k]==42); r.t[k]=43; assert(r.t[r.long]==43); "
              "assert(r.keyword=='while')");
        TString *rom=luaS_newliteral(L,"__index"); assert(isrom(rom));
        assert(rom==G(L)->tmname[TM_INDEX]);
        assert(isrom(G(L)->memerrmsg));
        for (int i=0;i<2000;i++) {
            char b[48]; snprintf(b,sizeof b,"unique RAM string %d",i);
            lua_pushstring(L,b); lua_pop(L,1);
            if (!(i%100)) lua_gc(L,LUA_GCCOLLECT,0);
        }
        run(L,"collectgarbage(); assert(r.bump()==2 and r.peek()==2); "
              "for i=1,100 do assert(r.make()()==2) end; "
              "local function make() return function() return 3 end end; "
              "local a=make(); assert(a==make()); assert(a()==3)");
        lua_close(L); assert(live_bytes==0);
        assert(luaR_header==image_header);
    }
    assert(munmap(memory,1024*1024)==0);
    puts("ROM runtime: read-only graph, interning, long-string keys, upvalues, RAM cache, GC and state recreation passed");
}
