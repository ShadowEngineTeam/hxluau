// string.dump and debug.sethook need the inside of the VM, so this is compiled with it.

#include "HxDebug.h"

#include "lua.h"
#include "lualib.h"
#include "Luau/CodeGen.h"

#include "lstate.h"
#include "lobject.h"
#include "lfunc.h"
#include "lgc.h"
#include "ldebug.h"
#include "lmem.h"
#include "Luau/Bytecode.h"
#include "Luau/BytecodeUtils.h"

#include <stdint.h>
#include <string.h>
#include <new>
#include <vector>

// ---------------------------------------------------------------- string.dump

static const char* const CHUNKS = "hxluau.bytecode";
static const char DUMP_HEADER[] = "\27HxLuau";
static const size_t DUMP_HEADER_SIZE = sizeof(DUMP_HEADER) - 1 + 8; // which function it is, and a checksum
static const int KEPT_VERSIONS = 8; // of chunks with the same name
// shortcut: string.dump forgets the oldest chunks but the first, the script itself. Serialize the function if it matters
static const int KEPT_CHUNKS = 128;

void hxluau_keep_bytecode(lua_State* L, const char* bytecode, size_t size)
{
    lua_getfield(L, LUA_REGISTRYINDEX, CHUNKS);
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    const TValue* function = L->top - 2;
    lua_pushstring(L, getstr(clvalue(function)->l.p->source));
    lua_rawget(L, -2);
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushstring(L, getstr(clvalue(L->top - 3)->l.p->source));
        lua_pushvalue(L, -2);
        lua_rawset(L, -4);

        // [1...KEPT_CHUNKS] are the names, [0] is how many there were
        lua_rawgeti(L, -2, 0);
        int slot = lua_tointeger(L, -1);
        lua_pop(L, 1);
        lua_pushinteger(L, slot + 1);
        lua_rawseti(L, -3, 0);
        slot = slot < KEPT_CHUNKS ? slot + 1 : 2 + (slot - KEPT_CHUNKS) % (KEPT_CHUNKS - 1);
        lua_rawgeti(L, -2, slot);
        if (lua_isstring(L, -1))
        {
            lua_pushnil(L);
            lua_rawset(L, -4);
        }
        else
            lua_pop(L, 1);
        lua_pushstring(L, getstr(clvalue(L->top - 3)->l.p->source));
        lua_rawseti(L, -3, slot);
    }

    // The newest is the first. Strings with the same content are the same one, so loading it again keeps nothing more
    lua_pushlstring(L, bytecode, size);
    int count = lua_objlen(L, -2);
    int found = count + 1;
    for (int i = 1; i <= count && found > count; i++)
    {
        lua_rawgeti(L, -2, i);
        if (lua_rawequal(L, -1, -2))
            found = i;
        lua_pop(L, 1);
    }
    if (found > KEPT_VERSIONS)
        found = KEPT_VERSIONS;
    for (int i = found; i > 1; i--)
    {
        lua_rawgeti(L, -2, i - 1);
        lua_rawseti(L, -3, i);
    }
    lua_rawseti(L, -2, 1);
    lua_pop(L, 2);
}

// The VM crashes on bytecode that is damaged or cut off
static uint32_t checksum(const char* data, size_t size)
{
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < size; i++)
        hash = (hash ^ uint8_t(data[i])) * 16777619u;
    return hash;
}

static Proto* findProto(Proto* p, int id)
{
    if (p->bytecodeid == id)
        return p;
    for (int i = 0; i < p->sizep; i++)
        if (Proto* found = findProto(p->p[i], id))
            return found;
    return NULL;
}

static int string_dump(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (lua_iscfunction(L, 1))
        luaL_error(L, "unable to dump given function");
    const Proto* p = clvalue(L->base)->l.p;

    lua_getfield(L, LUA_REGISTRYINDEX, CHUNKS);
    lua_pushstring(L, getstr(p->source));
    lua_rawget(L, -2);
    for (int i = 1, count = lua_istable(L, -1) ? lua_objlen(L, -1) : 0; i <= count; i++)
    {
        lua_rawgeti(L, -1, i);
        size_t size;
        const char* bytecode = lua_tolstring(L, -1, &size);
        // Chunks can share a name, so check that it is the one
        if (luau_load(L, "=dump", bytecode, size, 0) == 0)
        {
            const Proto* other = findProto(clvalue(L->top - 1)->l.p, p->bytecodeid);
            if (other && other->linedefined == p->linedefined && other->sizecode == p->sizecode && other->sizek == p->sizek &&
                other->numparams == p->numparams && other->nups == p->nups && other->sizep == p->sizep)
            {
                uint32_t values[] = {uint32_t(p->bytecodeid), checksum(bytecode, size)};
                char header[DUMP_HEADER_SIZE];
                memcpy(header, DUMP_HEADER, sizeof(DUMP_HEADER) - 1);
                for (int b = 0; b < 8; b++)
                    header[sizeof(DUMP_HEADER) - 1 + b] = char(values[b / 4] >> (b % 4 * 8));
                lua_pushlstring(L, header, sizeof(header));
                lua_pushvalue(L, -3);
                lua_concat(L, 2);
                return 1;
            }
        }
        lua_pop(L, 2);
    }
    luaL_error(L, "unable to dump given function");
    return 0;
}

int hxluau_is_dump(const char* data, size_t size)
{
    return size >= DUMP_HEADER_SIZE && memcmp(data, DUMP_HEADER, sizeof(DUMP_HEADER) - 1) == 0;
}

int hxluau_load_dump(lua_State* L, const char* chunkname, const char* data, size_t size)
{
    uint32_t values[2] = {0, 0};
    for (int b = 0; b < 8; b++)
        values[b / 4] |= uint32_t(uint8_t(data[sizeof(DUMP_HEADER) - 1 + b])) << (b % 4 * 8);
    const char* bytecode = data + DUMP_HEADER_SIZE;
    if (checksum(bytecode, size - DUMP_HEADER_SIZE) != values[1])
    {
        lua_pushfstring(L, "%s: damaged bytecode", chunkname);
        return LUA_ERRSYNTAX;
    }

    int status = luau_load(L, chunkname, bytecode, size - DUMP_HEADER_SIZE, 0);
    if (status != 0)
        return status;
    hxluau_keep_bytecode(L, bytecode, size - DUMP_HEADER_SIZE);

    Proto* p = findProto(clvalue(L->top - 1)->l.p, int(values[0]));
    if (p == NULL)
    {
        lua_pop(L, 1);
        lua_pushstring(L, "bad dump");
        return LUA_ERRSYNTAX;
    }

    luaL_checkstack(L, 2, NULL);
    Closure* closure = luaF_newLclosure(L, p->nups, L->gt, p);
    for (int i = 0; i < p->nups; i++)
        setnilvalue(&closure->l.uprefs[i]);
    setclvalue(L, L->top, closure);
    L->top++;
    // Every variable from outside is a new one with nothing in it
    for (int i = 0; i < p->nups; i++)
    {
        lua_pushnil(L);
        UpVal* variable = luaF_findupval(L, L->top - 1);
        setupvalue(L, &closure->l.uprefs[i], variable);
        luaC_barrier(L, closure, &closure->l.uprefs[i]);
        luaF_close(L, L->top - 1);
        lua_pop(L, 1);
    }
    lua_remove(L, -2);
    return 0;
}

// ---------------------------------------------------------------- debug.sethook

// Like in LuaJIT the hook is the same one for every coroutine. Calls of C functions do not count as call and return.

static const char* const HOOK = "hxluau.hook";
static const char* const HOOK_STATE = "hxluau.hookstate";

enum
{
    HOOK_CALL = 1,
    HOOK_RETURN = 2,
    HOOK_LINE = 4,
    HOOK_COUNT = 8
};

struct HookFrame
{
    const Proto* p;
    int pc;
    int line;
};

struct HookState
{
    int mask = 0;
    int count = 0;
    int left = 0;
    bool running = false;
    bool returned = false;
    lua_State* thread = NULL;
    std::vector<HookFrame> frames;
};

static void destroyHookState(lua_State*, void* data)
{
    ((HookState*)data)->~HookState();
}

static HookState* hookState(lua_State* L)
{
    lua_getfield(L, LUA_REGISTRYINDEX, HOOK_STATE);
    HookState* state = (HookState*)lua_touserdata(L, -1);
    lua_pop(L, 1);
    return state;
}

static LuauOpcode opcode(const Proto* p, int pc)
{
    return LuauOpcode(p->debuginsn ? p->debuginsn[pc] : LUAU_INSN_OP(p->code[pc]));
}

// Steps are only taken by what the host or C calls. For the rest every instruction becomes a breakpoint
static void setBreakpoints(lua_State* L, Proto* p, bool enable)
{
    if (p->sizecode == 0 || (!enable && !p->debuginsn))
        return;
    if (enable && p->execdata)
    {
        if (!L->global->ecb.disable)
            return;
        L->global->ecb.disable(L, p); // machine code has no breakpoints
    }
    if (!p->debuginsn)
    {
        p->debuginsn = luaM_newarray(L, p->sizecode, uint8_t, p->memcat);
        for (int i = 0; i < p->sizecode; i++)
            p->debuginsn[i] = LUAU_INSN_OP(p->code[i]);
    }
    int expected = -1; // the VM reads this one from another instruction, so it has to stay what it is
    for (int i = 0; i < p->sizecode;)
    {
        LuauOpcode op = LuauOpcode(p->debuginsn[i]);
        int next = i + Luau::getOpLength(op);
        if (i != expected && op != LOP_PREPVARARGS && op != LOP_BREAK && op != LOP_CAPTURE && op != LOP_FORGLOOP)
            p->code[i] = (p->code[i] & ~0xffu) | (enable ? uint8_t(LOP_BREAK) : p->debuginsn[i]);
        if (op == LOP_NAMECALLUDATA)
            expected = next;
        else if (Luau::isFastCall(op))
            expected = i + 1 + LUAU_INSN_C(p->code[i]);
        i = next;
    }
}

static void fire(lua_State* L, HookState* state, const char* event, int line)
{
    lua_getfield(L, LUA_REGISTRYINDEX, HOOK);
    if (!lua_isfunction(L, -1)) // turned off by itself just before
    {
        lua_pop(L, 1);
        return;
    }
    lua_pushstring(L, event);
    if (line >= 0)
        lua_pushinteger(L, line);
    else
        lua_pushnil(L);
    state->running = true;
    int status = lua_pcall(L, 2, 0, 0);
    state->running = false;
    if (status != 0)
        lua_error(L); // which is how scripts end what takes too long
}

static void step(lua_State* L, lua_Debug* ar)
{
    HookState* state = hookState(L);
    if (state->running)
        return;
    CallInfo* ci = L->ci;
    Proto* p = ci->p;
    if (state->mask == 0)
    {
        lua_singlestep(L, 0);
        setBreakpoints(L, p, false);
        return;
    }
    luaL_checkstack(L, LUA_MINSTACK, NULL);

    size_t depth = size_t(ci - L->base_ci);
    int pc = int(ci->savedpc - p->code) - 1;
    int line = ar->currentline;

    if (state->mask & HOOK_COUNT && --state->left <= 0)
    {
        state->left = state->count;
        fire(L, state, "count", -1);
    }

    if (state->thread != L)
    {
        state->thread = L;
        state->frames.clear();
        // What was called before does not count as a new call
        state->frames.resize(pc <= 1 ? depth : depth + 1, HookFrame{NULL, -1, -1});
        if (pc > 1)
            state->frames[depth].p = p;
        state->returned = false;
    }

    bool isNew = depth >= state->frames.size() || (state->returned && depth + 1 == state->frames.size());
    state->returned = false;
    if (isNew)
    {
        state->frames.resize(depth, HookFrame{NULL, -1, -1});
        state->frames.push_back(HookFrame{p, -1, -1});
        if (state->mask & HOOK_CALL)
            fire(L, state, "call", -1);
    }
    else
        state->frames.resize(depth + 1);

    HookFrame& frame = state->frames[depth];
    bool newLine = frame.pc < 0 || pc <= frame.pc || line != frame.line;
    frame.pc = pc;
    frame.line = line;
    if (state->mask & HOOK_LINE && newLine)
        fire(L, state, "line", line);

    LuauOpcode op = opcode(p, pc);
    if (op == LOP_RETURN)
    {
        state->returned = true;
        if (state->mask & HOOK_RETURN)
            fire(L, state, "return", -1);
    }
    else if (op == LOP_CALL || op == LOP_CALLFB || op == LOP_FASTPCALL)
    {
        Instruction call = p->code[op == LOP_FASTPCALL ? pc + 1 + LUAU_INSN_C(p->code[pc]) : pc];
        const TValue* called = L->base + LUAU_INSN_A(call);
        if (LUAU_INSN_B(call) != 1 && ttisthread(called + 1))
            lua_singlestep(thvalue(called + 1), 1); // coroutine.resume
        if (op == LOP_FASTPCALL)
            called++; // what pcall calls
        if (ttisfunction(called) && !clvalue(called)->isC)
            setBreakpoints(L, clvalue(called)->l.p, true);
    }
}

static int debug_sethook(lua_State* L)
{
    int shift = lua_isthread(L, 1) ? 1 : 0;
    HookState* state = hookState(L);

    int mask = 0;
    int count = 0;
    if (!lua_isnoneornil(L, shift + 1))
    {
        luaL_checktype(L, shift + 1, LUA_TFUNCTION);
        const char* events = luaL_checkstring(L, shift + 2);
        count = luaL_optinteger(L, shift + 3, 0);
        mask = (strchr(events, 'c') ? HOOK_CALL : 0) | (strchr(events, 'r') ? HOOK_RETURN : 0) | (strchr(events, 'l') ? HOOK_LINE : 0) |
               (count > 0 ? HOOK_COUNT : 0);
    }

    if (mask)
        lua_pushvalue(L, shift + 1);
    else
        lua_pushnil(L);
    lua_setfield(L, LUA_REGISTRYINDEX, HOOK);
    state->mask = mask;
    state->count = state->left = count;
    state->thread = NULL;

    if (mask)
    {
        lua_callbacks(L)->debugstep = step;
        lua_callbacks(L)->debugbreak = step;
        lua_singlestep(lua_mainthread(L), 1);
        lua_singlestep(L, 1);
        for (CallInfo* ci = L->ci; ci > L->base_ci; ci--)
            if (isLua(ci))
                setBreakpoints(L, ci->p, true);
    }
    if (Luau::CodeGen::isSupported())
        Luau::CodeGen::setNativeExecutionEnabled(L, mask == 0); // machine code takes no steps
    return 0;
}

static int debug_gethook(lua_State* L)
{
    HookState* state = hookState(L);
    lua_getfield(L, LUA_REGISTRYINDEX, HOOK);
    char events[4];
    int length = 0;
    if (state->mask & HOOK_CALL)
        events[length++] = 'c';
    if (state->mask & HOOK_RETURN)
        events[length++] = 'r';
    if (state->mask & HOOK_LINE)
        events[length++] = 'l';
    lua_pushlstring(L, events, length);
    lua_pushinteger(L, state->count);
    return 3;
}

void hxluau_open_debug(lua_State* L)
{
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, CHUNKS);

    new (lua_newuserdatadtor(L, sizeof(HookState), destroyHookState)) HookState();
    lua_setfield(L, LUA_REGISTRYINDEX, HOOK_STATE);

    lua_getglobal(L, "string");
    lua_pushcfunction(L, string_dump, "dump");
    lua_setfield(L, -2, "dump");
    lua_getglobal(L, "debug");
    lua_pushcfunction(L, debug_sethook, "sethook");
    lua_setfield(L, -2, "sethook");
    lua_pushcfunction(L, debug_gethook, "gethook");
    lua_setfield(L, -2, "gethook");
    lua_pop(L, 2);
}
