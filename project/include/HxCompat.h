#ifndef HXLUAU_COMPAT_H
#define HXLUAU_COMPAT_H

#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

// Opens what Lua 5.1 and LuaJIT have and Luau leaves out: io, package, bit, jit, the rest of
// os and debug, collectgarbage, loadstring, load, loadfile, dofile and require.
void hxluau_open_compat(lua_State* L);

#ifdef __cplusplus
}
#endif

#endif // HXLUAU_COMPAT_H
