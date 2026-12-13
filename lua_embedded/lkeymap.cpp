#include "assert.h"
#include "log.h"

#include "lkeymap.hpp"
#include "lua.hpp"

extern "C" {
#include "lrom.h"               // for luaR_load()
}



namespace lua {

void load_keymap()
{
    global_lua_state L;

    status_t status = luaR_load(L);
    if ( status != LUA_OK )
        lua_error(L);  // Trigger _panic(L) with the error message.
    // ( -- chunk )

    // Establish a local environment for loading the keymap module instead of using the
    // global _G table. This prevents pollution of the global environment, while still
    // resolving accesses such as `print` or `fw` through __index = _G.
    lua_newtable(L);                // Create a new local environment.
    lua_newtable(L);                // Create its metatable.
    lua_pushglobaltable(L);         // Push _G
    lua_setfield(L, -2, "__index"); // metatable.__index = _G
    lua_setmetatable(L, -2);        // setmetatable(env, metatable)
    // ( -- chunk environment )
    lua_setupvalue(L, -2, 1);       // Set the _ENV upvalue to the new environment.
    // ( -- chunk )

    // Invoke the keymap module outside a protected environment; any runtime error will
    // trigger `_panic(L)`.
    lua_pushstring(L, "keymap");  // "keymap" is the module name.
    lua_call(L, 1, 1);
    // The module should return a module table.
    assert( lua_istable(L, -1) );
    // ( -- module-table )

    // Store the key-event handler in the registry under `&handle_key_event`.
    lua_pushlightuserdata(L, (void*)&handle_key_event);
    int type = lua_rawgeti(L, -2, 1);  // Retrieve the first entry in the table.
    assert( type == LUA_TFUNCTION );
    // ( -- module-table &handle_key_event handle_key_event )
    lua_settable(L, LUA_REGISTRYINDEX);
    // ( -- module-table )

    // Store the lamp-state handler in the registry under `&handle_lamp_state`.
    lua_pushlightuserdata(L, (void*)&handle_lamp_state);
    type = lua_rawgeti(L, -2, 2);  // Retrieve the second entry in the table.
    assert( type == LUA_TFUNCTION );
    // ( -- module-table &handle_lamp_state handle_lamp_state )
    lua_settable(L, LUA_REGISTRYINDEX);
    // ( -- module-table )

    // Clean up the local objects in the module that are no longer referenced.
    lua_gc(L, LUA_GCCOLLECT, 0);
    LOG_DEBUG("Lua: current memory usage = %d KB", lua_gc(L, LUA_GCCOUNT, 0));
    lua_settop(L, 0);
}

void handle_key_event(unsigned slot_index, bool is_press)
{
    global_lua_state L;

    lua_pushlightuserdata(L, (void*)&handle_key_event);
    lua_gettable(L, LUA_REGISTRYINDEX);
    // ( -- handle_key_event )
    lua_pushinteger(L, slot_index);
    lua_pushboolean(L, is_press);
    // ( -- handle_key_event slot_index is_press )
    lua_call(L, 2, 0);  // Invoke handle_key_event() outside a protected environment.
    // ( -- )
}

void handle_lamp_state(uint8_t lamp_state)
{
    global_lua_state L;

    lua_pushlightuserdata(L, (void*)&handle_lamp_state);
    lua_gettable(L, LUA_REGISTRYINDEX);
    // ( -- handle_lamp_state )
    lua_pushinteger(L, lamp_state);
    // ( -- handle_lamp_state lamp_state )
    lua_call(L, 1, 0);  // Invoke handle_lamp_state() outside a protected environment.
    // ( -- )
}

}
