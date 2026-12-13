// Embedded Lua runtime for ROM images and REPL binary chunks.

#pragma once

#include "log.h"

extern "C" {
// #include "lua.h"             // already included by lauxlib.h
#include "lauxlib.h"            // declares luaL_*().
}



// Output an error message in printf() fashion, automatically appending a newline.
// Pass dynamic messages as l_message("%s", message), so '%' characters in the message
// are not interpreted as conversions and the RAM string is copied into backup RAM.
#define l_message(...) LOG(LOG_LUA_ERROR, __VA_ARGS__)



namespace lua {

// Two categories of Lua functions that operate on `L` (lua_State):
//
// [lua_CFunction]
// - Signature: `int (*)(lua_State*)`
// - Receives its own stack frame for passing arguments and returning results.
// - Upon return, the Lua interpreter (e.g. `lua_pcall()`) automatically discards stack
//   elements below the returned results; manual cleanup is not required.
// - Should be self-contained: validate arguments using `luaL_check*()` or
//   `luaL_argcheck()`, and use `lua_error()` instead of C `assert()` to report errors.
//
// [C-side Lua utilities]
// - Examples: lua_insert(), lua::load_keymap(), lua::repl::execute(), ...
// - The state of the stack below the expected arguments is undefined.
// - Therefore, only negative indices (relative to the top of the stack) should be used
//   to reference stack elements reliably.

// Initialize a global Lua state shared by both the keymap and REPL modules.
// local declaration of `global_lua_state L;` provides access to the shared Lua state
// using `L` and asserts that the Lua stack is empty when it goes out of scope.
// Note that though the state is accessed by multiple subsystems, including timer
// callbacks, all accesses are serialized to prevent concurrent use.
class global_lua_state {
public:
    ~global_lua_state();

    // Bind the Lua ROM image in slot 0. Requires no live Lua states.
    // Return true if the image passes validation and is bound.
    static bool bind_rom_image();

    // Create the state and load the keymap using the bound image.
    static void init();

    static void destroy();

    operator lua_State*() { return L; }

private:
    static inline lua_State* L = nullptr;
};

// Type alias for Lua status codes (e.g. LUA_OK) defined in lua.h.
using status_t = int;

}
