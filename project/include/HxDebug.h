#ifndef HXLUAU_DEBUG_H
#define HXLUAU_DEBUG_H

#include "lua.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Keeps the bytecode of the chunk on top of the stack for string.dump. Does nothing before hxluau_open_compat.
void hxluau_keep_bytecode(lua_State* L, const char* bytecode, size_t size);

// Whether it comes from string.dump, and loading it: 0 with the function on the stack, or an error with its message.
int hxluau_is_dump(const char* data, size_t size);
int hxluau_load_dump(lua_State* L, const char* chunkname, const char* data, size_t size);

// string.dump, debug.sethook and debug.gethook, into the open string and debug libraries.
void hxluau_open_debug(lua_State* L);

#ifdef __cplusplus
}
#endif

#endif // HXLUAU_DEBUG_H
