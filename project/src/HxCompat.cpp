// hxcpp precompiled header must be included first
#include "hxcpp.h"

// Lua 5.1 and LuaJIT libraries for Luau. io and os follow liolib.c and loslib.c of Lua 5.1:
// Copyright (C) 1994-2012 Lua.org, PUC-Rio, under the MIT license.

#include "lua.h"
#include "lualib.h"
#include "HxCompat.h"
#include "HxDebug.h"
#include "LuauImpl.h"
#ifndef HXLUAU_DISABLE_REQUIRE
#include "HxRequire.h"
#endif

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <locale.h>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

// iOS, tvOS and the web can not start programs
#if defined(__EMSCRIPTEN__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
#define HXLUAU_NO_PROCESS 1
#endif

static const char* const FILE_HANDLE = "FILE*";
static const char* const IO_FILES = "hxluau.io";
static const int IO_INPUT = 1;
static const int IO_OUTPUT = 2;

// ---------------------------------------------------------------- platform

#if defined(_WIN32)
// The C functions take the ANSI code page, while Lua strings are UTF-8 here
static std::wstring wide(const char* text)
{
    int size = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    std::wstring result(size > 0 ? size - 1 : 0, L'\0');
    if (size > 1)
        MultiByteToWideChar(CP_UTF8, 0, text, -1, &result[0], size);
    return result;
}

static std::string narrow(const wchar_t* text)
{
    int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    std::string result(size > 0 ? size - 1 : 0, '\0');
    if (size > 1)
        WideCharToMultiByte(CP_UTF8, 0, text, -1, &result[0], size, NULL, NULL);
    return result;
}
#endif

static FILE* openFile(const char* path, const char* mode)
{
#if defined(_WIN32)
    return _wfopen(wide(path).c_str(), wide(mode).c_str());
#else
    return fopen(path, mode);
#endif
}

static FILE* openPipe(const char* command, const char* mode)
{
#if defined(HXLUAU_NO_PROCESS)
    errno = ENOSYS;
    return NULL;
#elif defined(_WIN32)
    return _wpopen(wide(command).c_str(), wide(mode).c_str());
#else
    fflush(NULL);
    return popen(command, mode);
#endif
}

static int closePipe(FILE* file)
{
#if defined(HXLUAU_NO_PROCESS)
    return -1;
#elif defined(_WIN32)
    return _pclose(file);
#else
    return pclose(file);
#endif
}

static int seekFile(FILE* file, double offset, int whence)
{
#if defined(_WIN32)
    return _fseeki64(file, (long long)offset, whence);
#else
    return fseeko(file, (off_t)offset, whence);
#endif
}

static double tellFile(FILE* file)
{
#if defined(_WIN32)
    return (double)_ftelli64(file);
#else
    return (double)ftello(file);
#endif
}

// ---------------------------------------------------------------- io

enum FileKind
{
    FILE_STANDARD,
    FILE_REGULAR,
    FILE_PIPE
};

struct FileHandle
{
    FILE* file;
    FileKind kind;
};

static int pushResult(lua_State* L, bool ok, const char* filename)
{
    int code = errno; // calls to the Lua API may change it
    if (ok)
    {
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushnil(L);
    if (filename)
        lua_pushfstring(L, "%s: %s", filename, strerror(code));
    else
        lua_pushfstring(L, "%s", strerror(code));
    lua_pushinteger(L, code);
    return 3;
}

static void collectFile(lua_State*, void* data)
{
    FileHandle* handle = (FileHandle*)data;
    if (handle->file == NULL || handle->kind == FILE_STANDARD)
        return;
    if (handle->kind == FILE_PIPE)
        closePipe(handle->file);
    else
        fclose(handle->file);
    handle->file = NULL;
}

static FileHandle* newFile(lua_State* L, FileKind kind)
{
    FileHandle* handle = (FileHandle*)lua_newuserdatadtor(L, sizeof(FileHandle), collectFile);
    handle->file = NULL; // closed until it is opened, so an error can not leave it open
    handle->kind = kind;
    luaL_getmetatable(L, FILE_HANDLE);
    lua_setmetatable(L, -2);
    return handle;
}

static FileHandle* toHandle(lua_State* L, int index)
{
    return (FileHandle*)luaL_checkudata(L, index, FILE_HANDLE);
}

static FILE* toFile(lua_State* L, int index)
{
    FileHandle* handle = toHandle(L, index);
    if (handle->file == NULL)
        luaL_error(L, "attempt to use a closed file");
    return handle->file;
}

static void pushDefault(lua_State* L, int which)
{
    lua_getfield(L, LUA_REGISTRYINDEX, IO_FILES);
    lua_rawgeti(L, -1, which);
    lua_remove(L, -2);
}

static FILE* defaultFile(lua_State* L, int which)
{
    pushDefault(L, which);
    FILE* file = ((FileHandle*)lua_touserdata(L, -1))->file;
    lua_pop(L, 1);
    if (file == NULL)
        luaL_error(L, "standard %s file is closed", which == IO_INPUT ? "input" : "output");
    return file;
}

static int closeHandle(lua_State* L, FileHandle* handle)
{
    FILE* file = handle->file;
    if (handle->kind == FILE_STANDARD)
    {
        // The game goes on using them
        fflush(file);
        lua_pushnil(L);
        lua_pushstring(L, "cannot close standard file");
        return 2;
    }
    handle->file = NULL;
    return pushResult(L, handle->kind == FILE_PIPE ? closePipe(file) != -1 : fclose(file) == 0, NULL);
}

static int io_close(lua_State* L)
{
    if (lua_isnone(L, 1))
        pushDefault(L, IO_OUTPUT);
    toFile(L, 1);
    return closeHandle(L, toHandle(L, 1));
}

static int io_type(lua_State* L)
{
    luaL_checkany(L, 1);
    void* data = lua_touserdata(L, 1);
    luaL_getmetatable(L, FILE_HANDLE);
    if (data == NULL || !lua_getmetatable(L, 1) || !lua_rawequal(L, -2, -1))
        lua_pushnil(L);
    else
        lua_pushstring(L, ((FileHandle*)data)->file == NULL ? "closed file" : "file");
    return 1;
}

static int file_tostring(lua_State* L)
{
    FileHandle* handle = toHandle(L, 1);
    if (handle->file == NULL)
        lua_pushstring(L, "file (closed)");
    else
        lua_pushfstring(L, "file (%p)", (void*)handle->file);
    return 1;
}

static int io_open(lua_State* L)
{
    const char* filename = luaL_checkstring(L, 1);
    const char* mode = luaL_optstring(L, 2, "r");
    // Some C libraries end the program for others
    const char* rest = mode;
    if (*rest == '\0' || strchr("rwa", *rest++) == NULL)
        luaL_argerror(L, 2, "invalid mode");
    if (strspn(rest, "+b") != strlen(rest))
        luaL_argerror(L, 2, "invalid mode");
    FileHandle* handle = newFile(L, FILE_REGULAR);
    handle->file = openFile(filename, mode);
    return handle->file ? 1 : pushResult(L, false, filename);
}

static int io_popen(lua_State* L)
{
    const char* command = luaL_checkstring(L, 1);
    const char* mode = luaL_optstring(L, 2, "r");
    if ((mode[0] != 'r' && mode[0] != 'w') || strspn(mode + 1, "bt") != strlen(mode + 1))
        luaL_argerror(L, 2, "invalid mode");
    FileHandle* handle = newFile(L, FILE_PIPE);
#if defined(_WIN32)
    handle->file = openPipe(command, mode);
#else
    handle->file = openPipe(command, mode[0] == 'r' ? "r" : "w");
#endif
    return handle->file ? 1 : pushResult(L, false, command);
}

static int io_tmpfile(lua_State* L)
{
    FileHandle* handle = newFile(L, FILE_REGULAR);
    handle->file = tmpfile();
    return handle->file ? 1 : pushResult(L, false, NULL);
}

static void fileError(lua_State* L, int arg, const char* filename)
{
    lua_pushfstring(L, "%s: %s", filename, strerror(errno));
    luaL_argerror(L, arg, lua_tostring(L, -1));
}

static int setDefault(lua_State* L, int which, const char* mode)
{
    if (!lua_isnoneornil(L, 1))
    {
        lua_getfield(L, LUA_REGISTRYINDEX, IO_FILES);
        if (lua_type(L, 1) == LUA_TSTRING)
        {
            const char* filename = lua_tostring(L, 1);
            FileHandle* handle = newFile(L, FILE_REGULAR);
            handle->file = openFile(filename, mode);
            if (handle->file == NULL)
                fileError(L, 1, filename);
        }
        else
        {
            toFile(L, 1);
            lua_pushvalue(L, 1);
        }
        lua_rawseti(L, -2, which);
        lua_pop(L, 1);
    }
    pushDefault(L, which);
    return 1;
}

static int io_input(lua_State* L)
{
    return setDefault(L, IO_INPUT, "r");
}

static int io_output(lua_State* L)
{
    return setDefault(L, IO_OUTPUT, "w");
}

static bool readNumber(lua_State* L, FILE* file)
{
    double number;
    if (fscanf(file, "%lf", &number) == 1)
    {
        lua_pushnumber(L, number);
        return true;
    }
    lua_pushnil(L);
    return false;
}

static bool testEof(lua_State* L, FILE* file)
{
    int c = getc(file);
    ungetc(c, file);
    lua_pushlstring(L, "", 0);
    return c != EOF;
}

static bool readLine(lua_State* L, FILE* file, bool keepEnd)
{
    luaL_Buffer buffer;
    luaL_buffinit(L, &buffer);
    int c;
    bool any = false;
    while ((c = getc(file)) != EOF)
    {
        any = true;
        if (c != '\n' || keepEnd)
            luaL_addchar(&buffer, c);
        if (c == '\n')
            break;
    }
    luaL_pushresult(&buffer);
    return any;
}

static bool readChars(lua_State* L, FILE* file, size_t count)
{
    luaL_Buffer buffer;
    luaL_buffinit(L, &buffer);
    size_t total = 0;
    while (count > 0)
    {
        size_t wanted = count < 4096 ? count : 4096;
        char* data = luaL_prepbuffsize(&buffer, wanted);
        size_t got = fread(data, 1, wanted, file);
        buffer.p += got;
        total += got;
        count -= got;
        if (got < wanted)
            break;
    }
    luaL_pushresult(&buffer);
    return total > 0;
}

static bool readFormat(lua_State* L, FILE* file, int index, int arg)
{
    if (lua_type(L, index) == LUA_TNUMBER)
    {
        double count = lua_tonumber(L, index);
        return count <= 0 ? testEof(L, file) : readChars(L, file, (size_t)count);
    }
    const char* format = lua_tostring(L, index);
    if (format == NULL)
        luaL_argerror(L, arg, "invalid option");
    if (format[0] == '*')
        format++;
    switch (format[0])
    {
    case 'n':
        return readNumber(L, file);
    case 'l':
        return readLine(L, file, false);
    case 'L':
        return readLine(L, file, true);
    case 'a':
        readChars(L, file, (size_t)-1);
        return true;
    default:
        luaL_argerror(L, arg, "invalid format");
        return false;
    }
}

static int readFile(lua_State* L, FILE* file, int first)
{
    int count = lua_gettop(L) - first + 1;
    int results = 0;
    bool ok = true;
    clearerr(file);
    luaL_checkstack(L, count + LUA_MINSTACK, "too many arguments");
    if (count <= 0)
    {
        ok = readLine(L, file, false);
        results = 1;
    }
    else
        for (int i = 0; i < count && ok; i++)
        {
            ok = readFormat(L, file, first + i, first + i);
            results++;
        }
    if (ferror(file))
        return pushResult(L, false, NULL);
    if (!ok)
    {
        lua_pop(L, 1);
        lua_pushnil(L);
    }
    return results;
}

static int io_read(lua_State* L)
{
    return readFile(L, defaultFile(L, IO_INPUT), 1);
}

static int file_read(lua_State* L)
{
    return readFile(L, toFile(L, 1), 2);
}

// Upvalues: the file, whether to close it at its end, and the formats
static int nextLine(lua_State* L)
{
    FileHandle* handle = (FileHandle*)lua_touserdata(L, lua_upvalueindex(1));
    if (handle->file == NULL)
        luaL_error(L, "file is already closed");
    lua_settop(L, 0);
    int formats = lua_tointeger(L, lua_upvalueindex(3));
    luaL_checkstack(L, formats, "too many arguments");
    for (int i = 0; i < formats; i++)
        lua_pushvalue(L, lua_upvalueindex(4 + i));
    int results = readFile(L, handle->file, 1);
    if (lua_isnil(L, -results))
    {
        if (results > 1)
            luaL_error(L, "%s", lua_tostring(L, -results + 1)); // reading failed
        if (lua_toboolean(L, lua_upvalueindex(2)))
        {
            lua_settop(L, 0);
            closeHandle(L, handle);
        }
        return 0;
    }
    return results;
}

// The formats are from `first` on, and the file is on top
static int pushLines(lua_State* L, int first, int last, bool close)
{
    int formats = last - first + 1;
    if (formats < 0)
        formats = 0;
    lua_pushboolean(L, close);
    lua_pushinteger(L, formats);
    for (int i = 0; i < formats; i++)
        lua_pushvalue(L, first + i);
    lua_pushcclosure(L, nextLine, "lines", 3 + formats);
    return 1;
}

static int file_lines(lua_State* L)
{
    toFile(L, 1);
    int last = lua_gettop(L);
    lua_pushvalue(L, 1);
    return pushLines(L, 2, last, false);
}

static int io_lines(lua_State* L)
{
    int last = lua_gettop(L);
    if (lua_isnoneornil(L, 1))
    {
        defaultFile(L, IO_INPUT);
        pushDefault(L, IO_INPUT);
        return pushLines(L, 2, last, false);
    }
    const char* filename = luaL_checkstring(L, 1);
    FileHandle* handle = newFile(L, FILE_REGULAR);
    handle->file = openFile(filename, "r");
    if (handle->file == NULL)
        fileError(L, 1, filename);
    return pushLines(L, 2, last, true);
}

static bool writeFile(lua_State* L, FILE* file, int first)
{
    bool ok = true;
    for (int i = first, last = lua_gettop(L); i <= last; i++)
    {
        size_t length;
        const char* text = luaL_checklstring(L, i, &length);
        ok = ok && fwrite(text, 1, length, file) == length;
    }
    return ok;
}

static int io_write(lua_State* L)
{
    FILE* file = defaultFile(L, IO_OUTPUT);
    if (!writeFile(L, file, 1))
        return pushResult(L, false, NULL);
    pushDefault(L, IO_OUTPUT);
    return 1;
}

static int file_write(lua_State* L)
{
    if (!writeFile(L, toFile(L, 1), 2))
        return pushResult(L, false, NULL);
    lua_pushvalue(L, 1); // so that calls can follow each other, as since Lua 5.2
    return 1;
}

static int file_seek(lua_State* L)
{
    static const int modes[] = {SEEK_SET, SEEK_CUR, SEEK_END};
    static const char* const names[] = {"set", "cur", "end", NULL};
    FILE* file = toFile(L, 1);
    int mode = luaL_checkoption(L, 2, "cur", names);
    double offset = luaL_optnumber(L, 3, 0);
    if (seekFile(file, offset, modes[mode]) != 0)
        return pushResult(L, false, NULL);
    lua_pushnumber(L, tellFile(file));
    return 1;
}

static int file_setvbuf(lua_State* L)
{
    static const int modes[] = {_IONBF, _IOFBF, _IOLBF};
    static const char* const names[] = {"no", "full", "line", NULL};
    FILE* file = toFile(L, 1);
    int mode = luaL_checkoption(L, 2, NULL, names);
    int size = luaL_optinteger(L, 3, BUFSIZ);
    return pushResult(L, setvbuf(file, NULL, modes[mode], size < 2 ? 2 : size) == 0, NULL);
}

static int io_flush(lua_State* L)
{
    return pushResult(L, fflush(defaultFile(L, IO_OUTPUT)) == 0, NULL);
}

static int file_flush(lua_State* L)
{
    return pushResult(L, fflush(toFile(L, 1)) == 0, NULL);
}

static const luaL_Reg ioFunctions[] = {
    {"close", io_close},
    {"flush", io_flush},
    {"input", io_input},
    {"lines", io_lines},
    {"open", io_open},
    {"output", io_output},
    {"popen", io_popen},
    {"read", io_read},
    {"tmpfile", io_tmpfile},
    {"type", io_type},
    {"write", io_write},
    {NULL, NULL},
};

static const luaL_Reg fileFunctions[] = {
    {"close", io_close},
    {"flush", file_flush},
    {"lines", file_lines},
    {"read", file_read},
    {"seek", file_seek},
    {"setvbuf", file_setvbuf},
    {"write", file_write},
    {"__tostring", file_tostring},
    {NULL, NULL},
};

static void addStandardFile(lua_State* L, FILE* file, int which, const char* name)
{
    newFile(L, FILE_STANDARD)->file = file;
    if (which > 0)
    {
        lua_getfield(L, LUA_REGISTRYINDEX, IO_FILES);
        lua_pushvalue(L, -2);
        lua_rawseti(L, -2, which);
        lua_pop(L, 1);
    }
    lua_setfield(L, -2, name);
}

static void openIo(lua_State* L)
{
    luaL_newmetatable(L, FILE_HANDLE);
    lua_pushvalue(L, -1);
    lua_setfield(L, -2, "__index");
    luaL_register(L, NULL, fileFunctions);
    lua_pop(L, 1);

    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, IO_FILES);

    luaL_register(L, "io", ioFunctions);
    addStandardFile(L, stdin, IO_INPUT, "stdin");
    addStandardFile(L, stdout, IO_OUTPUT, "stdout");
    addStandardFile(L, stderr, 0, "stderr");
    lua_pop(L, 1);
}

// ---------------------------------------------------------------- os

static int os_execute(lua_State* L)
{
    const char* command = luaL_optstring(L, 1, NULL);
#if defined(HXLUAU_NO_PROCESS)
    lua_pushinteger(L, command ? -1 : 0);
#elif defined(_WIN32)
    lua_pushinteger(L, command ? _wsystem(wide(command).c_str()) : system(NULL));
#else
    lua_pushinteger(L, system(command));
#endif
    return 1;
}

static int os_exit(lua_State* L)
{
    int code = EXIT_SUCCESS;
    if (lua_isboolean(L, 1))
        code = lua_toboolean(L, 1) ? EXIT_SUCCESS : EXIT_FAILURE;
    else
        code = luaL_optinteger(L, 1, EXIT_SUCCESS);
    exit(code);
    return 0;
}

static int os_getenv(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
#if defined(_WIN32)
    const wchar_t* value = _wgetenv(wide(name).c_str());
    if (value)
        lua_pushstring(L, narrow(value).c_str());
#else
    const char* value = getenv(name);
    if (value)
        lua_pushstring(L, value);
#endif
    else
        lua_pushnil(L);
    return 1;
}

static int os_remove(lua_State* L)
{
    const char* filename = luaL_checkstring(L, 1);
#if defined(_WIN32)
    return pushResult(L, _wremove(wide(filename).c_str()) == 0, filename);
#else
    return pushResult(L, remove(filename) == 0, filename);
#endif
}

static int os_rename(lua_State* L)
{
    const char* from = luaL_checkstring(L, 1);
    const char* to = luaL_checkstring(L, 2);
#if defined(_WIN32)
    return pushResult(L, _wrename(wide(from).c_str(), wide(to).c_str()) == 0, from);
#else
    return pushResult(L, rename(from, to) == 0, from);
#endif
}

static int os_setlocale(lua_State* L)
{
    static const int categories[] = {LC_ALL, LC_COLLATE, LC_CTYPE, LC_MONETARY, LC_NUMERIC, LC_TIME};
    static const char* const names[] = {"all", "collate", "ctype", "monetary", "numeric", "time", NULL};
    const char* locale = luaL_optstring(L, 1, NULL);
    int category = luaL_checkoption(L, 2, "all", names);
    lua_pushstring(L, setlocale(categories[category], locale));
    return 1;
}

static int os_tmpname(lua_State* L)
{
#if defined(_WIN32)
    wchar_t folder[MAX_PATH + 1];
    wchar_t name[MAX_PATH + 1];
    if (GetTempPathW(MAX_PATH, folder) == 0 || GetTempFileNameW(folder, L"lua", 0, name) == 0)
        luaL_error(L, "unable to generate a unique filename");
    lua_pushstring(L, narrow(name).c_str());
#else
    const char* folder = getenv("TMPDIR"); // set on Apple's systems, and by some launchers on Android
    std::string name = std::string(folder && *folder ? folder : "/tmp") + "/lua_XXXXXX";
    int file = mkstemp(&name[0]);
    if (file == -1)
    {
        // Android has no /tmp
        name = "./lua_XXXXXX";
        file = mkstemp(&name[0]);
    }
    if (file == -1)
        luaL_error(L, "unable to generate a unique filename");
    close(file);
    lua_pushstring(L, name.c_str());
#endif
    return 1;
}

static const luaL_Reg osFunctions[] = {
    {"execute", os_execute},
    {"exit", os_exit},
    {"getenv", os_getenv},
    {"remove", os_remove},
    {"rename", os_rename},
    {"setlocale", os_setlocale},
    {"tmpname", os_tmpname},
    {NULL, NULL},
};

// ---------------------------------------------------------------- bit

static uint32_t toBits(lua_State* L, int index)
{
    double number = fmod(nearbyint(luaL_checknumber(L, index)), 4294967296.0);
    return (uint32_t)(int64_t)number;
}

static int pushBits(lua_State* L, uint32_t bits)
{
    lua_pushinteger(L, (int32_t)bits);
    return 1;
}

static int bit_tobit(lua_State* L)
{
    return pushBits(L, toBits(L, 1));
}

static int bit_bnot(lua_State* L)
{
    return pushBits(L, ~toBits(L, 1));
}

static int bit_bswap(lua_State* L)
{
    uint32_t b = toBits(L, 1);
    return pushBits(L, (b >> 24) | ((b >> 8) & 0xff00) | ((b & 0xff00) << 8) | (b << 24));
}

static int bit_band(lua_State* L)
{
    uint32_t b = toBits(L, 1);
    for (int i = lua_gettop(L); i > 1; i--)
        b &= toBits(L, i);
    return pushBits(L, b);
}

static int bit_bor(lua_State* L)
{
    uint32_t b = toBits(L, 1);
    for (int i = lua_gettop(L); i > 1; i--)
        b |= toBits(L, i);
    return pushBits(L, b);
}

static int bit_bxor(lua_State* L)
{
    uint32_t b = toBits(L, 1);
    for (int i = lua_gettop(L); i > 1; i--)
        b ^= toBits(L, i);
    return pushBits(L, b);
}

static int bit_lshift(lua_State* L)
{
    return pushBits(L, toBits(L, 1) << (toBits(L, 2) & 31));
}

static int bit_rshift(lua_State* L)
{
    return pushBits(L, toBits(L, 1) >> (toBits(L, 2) & 31));
}

static int bit_arshift(lua_State* L)
{
    return pushBits(L, (uint32_t)((int32_t)toBits(L, 1) >> (toBits(L, 2) & 31)));
}

static int bit_rol(lua_State* L)
{
    uint32_t b = toBits(L, 1);
    uint32_t n = toBits(L, 2) & 31;
    return pushBits(L, n ? (b << n) | (b >> (32 - n)) : b);
}

static int bit_ror(lua_State* L)
{
    uint32_t b = toBits(L, 1);
    uint32_t n = toBits(L, 2) & 31;
    return pushBits(L, n ? (b >> n) | (b << (32 - n)) : b);
}

static int bit_tohex(lua_State* L)
{
    uint32_t b = toBits(L, 1);
    int32_t digits = lua_isnoneornil(L, 2) ? 8 : (int32_t)toBits(L, 2);
    const char* characters = digits < 0 ? "0123456789ABCDEF" : "0123456789abcdef";
    if (digits < 0)
        digits = digits <= -8 ? 8 : -digits;
    if (digits > 8)
        digits = 8;
    char text[8];
    for (int i = digits; --i >= 0; b >>= 4)
        text[i] = characters[b & 15];
    lua_pushlstring(L, text, digits);
    return 1;
}

static const luaL_Reg bitFunctions[] = {
    {"arshift", bit_arshift},
    {"band", bit_band},
    {"bnot", bit_bnot},
    {"bor", bit_bor},
    {"bswap", bit_bswap},
    {"bxor", bit_bxor},
    {"lshift", bit_lshift},
    {"rol", bit_rol},
    {"ror", bit_ror},
    {"rshift", bit_rshift},
    {"tobit", bit_tobit},
    {"tohex", bit_tohex},
    {NULL, NULL},
};

// ---------------------------------------------------------------- debug

static lua_State* threadArgument(lua_State* L, int* shift)
{
    *shift = lua_isthread(L, 1) ? 1 : 0;
    return *shift ? lua_tothread(L, 1) : L;
}

static int debug_getinfo(lua_State* L)
{
    int shift;
    lua_State* thread = threadArgument(L, &shift);
    const char* options = luaL_optstring(L, shift + 2, "nSluf");
    lua_Debug info;
    memset(&info, 0, sizeof(info));

    bool isFunction = lua_isfunction(L, shift + 1);
    int found;
    if (isFunction)
    {
        lua_pushvalue(L, shift + 1);
        found = lua_getinfo(L, -1, "sluan", &info);
        lua_pop(L, 1);
    }
    else
    {
        int level = luaL_checkinteger(L, shift + 1);
        if (level < 0)
        {
            lua_pushnil(L);
            return 1;
        }
        found = lua_getinfo(thread, level, "sluanf", &info); // leaves the function on its stack
        if (found && thread != L)
            lua_xmove(thread, L, 1);
    }
    if (!found)
    {
        lua_pushnil(L);
        return 1;
    }
    int function = isFunction ? shift + 1 : lua_gettop(L);

    lua_newtable(L);
    bool isC = info.what && strcmp(info.what, "C") == 0;
    // Luau does not tell, but only a chunk takes anything, has no name and starts at line 1
    bool isMain = !isC && info.linedefined <= 1 && info.isvararg && (!info.name || !*info.name);
    if (strchr(options, 'S'))
    {
        const char* source = info.source ? info.source : "=?";
        // Files are loaded by their plain path here
        if (isC)
            source = "=[C]";
        lua_pushfstring(L, *source == '=' || *source == '@' ? "%s" : "@%s", source);
        lua_setfield(L, -2, "source");
        lua_pushstring(L, isC ? "[C]" : *source == '=' || *source == '@' ? source + 1 : source);
        lua_setfield(L, -2, "short_src");
        lua_pushinteger(L, isC ? -1 : isMain ? 0 : info.linedefined);
        lua_setfield(L, -2, "linedefined");
        lua_pushstring(L, isC ? "C" : isMain ? "main" : "Lua");
        lua_setfield(L, -2, "what");
    }
    if (strchr(options, 'l'))
    {
        lua_pushinteger(L, isC || isFunction ? -1 : info.currentline);
        lua_setfield(L, -2, "currentline");
    }
    if (strchr(options, 'u'))
    {
        lua_pushinteger(L, info.nupvals);
        lua_setfield(L, -2, "nups");
        lua_pushinteger(L, info.nparams);
        lua_setfield(L, -2, "nparams");
        lua_pushboolean(L, info.isvararg);
        lua_setfield(L, -2, "isvararg");
    }
    if (strchr(options, 'n'))
    {
        if (!isFunction && info.name && *info.name)
        {
            lua_pushstring(L, info.name);
            lua_setfield(L, -2, "name");
        }
        lua_pushstring(L, "");
        lua_setfield(L, -2, "namewhat");
    }
    if (strchr(options, 'f'))
    {
        lua_pushvalue(L, function);
        lua_setfield(L, -2, "func");
    }
    return 1;
}

static int debug_getlocal(lua_State* L)
{
    int shift;
    lua_State* thread = threadArgument(L, &shift);
    int level = luaL_checkinteger(L, shift + 1);
    lua_Debug info;
    if (level < 0 || !lua_getinfo(thread, level, "s", &info))
        luaL_argerror(L, shift + 1, "level out of range");
    const char* name = lua_getlocal(thread, level, luaL_checkinteger(L, shift + 2));
    if (name == NULL)
    {
        lua_pushnil(L);
        return 1;
    }
    if (thread != L)
        lua_xmove(thread, L, 1);
    lua_pushstring(L, name);
    lua_insert(L, -2);
    return 2;
}

static int debug_getupvalue(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    const char* name = lua_getupvalue(L, 1, luaL_checkinteger(L, 2));
    if (name == NULL)
        return 0;
    lua_pushstring(L, name);
    lua_insert(L, -2);
    return 2;
}

static int debug_setupvalue(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    luaL_checkany(L, 3);
    int index = luaL_checkinteger(L, 2);
    lua_settop(L, 3);
    const char* name = lua_setupvalue(L, 1, index);
    if (name == NULL)
        return 0;
    lua_pushstring(L, name);
    return 1;
}

static int debug_getmetatable(lua_State* L)
{
    luaL_checkany(L, 1);
    if (!lua_getmetatable(L, 1))
        lua_pushnil(L);
    return 1;
}

static int debug_setmetatable(lua_State* L)
{
    if (!lua_isnil(L, 2))
        luaL_checktype(L, 2, LUA_TTABLE);
    lua_settop(L, 2);
    lua_setmetatable(L, 1);
    lua_pushboolean(L, 1);
    return 1;
}

static int debug_getregistry(lua_State* L)
{
    lua_pushvalue(L, LUA_REGISTRYINDEX);
    return 1;
}

static const luaL_Reg debugFunctions[] = {
    {"getinfo", debug_getinfo},
    {"getlocal", debug_getlocal},
    {"getmetatable", debug_getmetatable},
    {"getregistry", debug_getregistry},
    {"getupvalue", debug_getupvalue},
    {"setmetatable", debug_setmetatable},
    {"setupvalue", debug_setupvalue},
    {NULL, NULL},
};

// ---------------------------------------------------------------- the globals

static int base_collectgarbage(lua_State* L)
{
    static const char* const names[] = {"stop", "restart", "collect", "count", "step", "setpause", "setstepmul", "isrunning", NULL};
    static const int options[] = {LUA_GCSTOP, LUA_GCRESTART, LUA_GCCOLLECT, LUA_GCCOUNT, LUA_GCSTEP, LUA_GCSETGOAL, LUA_GCSETSTEPMUL, LUA_GCISRUNNING};
    int option = options[luaL_checkoption(L, 1, "collect", names)];
    int value = luaL_optinteger(L, 2, 0);
    switch (option)
    {
    case LUA_GCCOUNT:
        lua_pushnumber(L, lua_gc(L, LUA_GCCOUNT, 0) + lua_gc(L, LUA_GCCOUNTB, 0) / 1024.0);
        break;
    case LUA_GCSTEP:
    case LUA_GCISRUNNING:
        lua_pushboolean(L, lua_gc(L, option, value));
        break;
    default:
        lua_pushinteger(L, lua_gc(L, option, value));
    }
    return 1;
}

static int loadResult(lua_State* L, int status)
{
    if (status == 0)
        return 1;
    lua_pushnil(L);
    lua_insert(L, -2);
    return 2;
}

static int base_loadstring(lua_State* L)
{
    size_t length;
    const char* source = luaL_checklstring(L, 1, &length);
    const char* name = luaL_optstring(L, 2, source);
    return loadResult(L, hxluau_load_buffer(L, name, source, length));
}

static int base_load(lua_State* L)
{
    if (lua_type(L, 1) == LUA_TSTRING)
        return base_loadstring(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    const char* name = luaL_optstring(L, 2, "=(load)");

    // The parts are kept in a table, as an error must not leak what C++ holds
    lua_newtable(L);
    int parts = lua_gettop(L);
    for (int i = 1;; i++)
    {
        lua_pushvalue(L, 1);
        lua_call(L, 0, 1);
        if (lua_isnil(L, -1))
            break;
        if (lua_type(L, -1) != LUA_TSTRING)
            luaL_error(L, "reader function must return a string");
        if (lua_objlen(L, -1) == 0)
            break;
        lua_rawseti(L, parts, i);
    }
    lua_pop(L, 1);

    luaL_Buffer buffer;
    luaL_buffinit(L, &buffer);
    for (int i = 1, count = lua_objlen(L, parts); i <= count; i++)
    {
        lua_rawgeti(L, parts, i);
        luaL_addvalue(&buffer);
    }
    luaL_pushresult(&buffer);
    size_t length;
    const char* source = lua_tolstring(L, -1, &length);
    return loadResult(L, hxluau_load_buffer(L, name, source, length));
}

static int loadFile(lua_State* L, const char* filename)
{
    FILE* file = openFile(filename, "rb");
    if (file == NULL)
    {
        lua_pushfstring(L, "cannot open %s", filename);
        return -1;
    }
    readChars(L, file, (size_t)-1);
    fclose(file);
    size_t length;
    const char* source = lua_tolstring(L, -1, &length);
    // Its first line can say what runs it
    if (length > 0 && source[0] == '#')
        while (length > 0 && *source != '\n')
        {
            source++;
            length--;
        }
    int status = hxluau_load_buffer(L, filename, source, length);
    lua_remove(L, -2);
    return status;
}

static int base_loadfile(lua_State* L)
{
    return loadResult(L, loadFile(L, luaL_checkstring(L, 1)));
}

static int base_dofile(lua_State* L)
{
    const char* filename = luaL_checkstring(L, 1);
    lua_settop(L, 1);
    if (loadFile(L, filename) != 0)
        lua_error(L);
    lua_call(L, 0, LUA_MULTRET);
    return lua_gettop(L) - 1;
}

// ---------------------------------------------------------------- package

static bool exists(const char* path)
{
    FILE* file = openFile(path, "r");
    if (file)
        fclose(file);
    return file != NULL;
}

static void pushReplaced(lua_State* L, const char* text, char wanted, const char* replacement)
{
    luaL_Buffer buffer;
    luaL_buffinit(L, &buffer);
    for (; *text; text++)
        if (*text == wanted)
            luaL_addstring(&buffer, replacement);
        else
            luaL_addchar(&buffer, *text);
    luaL_pushresult(&buffer);
}

// Upvalues: the package table and Luau's own require, if there is one
static int base_require(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    // "./module", "../module" and "@alias/module" are Luau's
    if ((name[0] == '@' || strncmp(name, "./", 2) == 0 || strncmp(name, "../", 3) == 0) && lua_isfunction(L, lua_upvalueindex(2)))
    {
        lua_pushvalue(L, lua_upvalueindex(2));
        lua_pushvalue(L, 1);
        lua_call(L, 1, 1);
        return 1;
    }

    lua_settop(L, 1);
    lua_getfield(L, lua_upvalueindex(1), "loaded"); // 2
    lua_getfield(L, 2, name);
    if (lua_toboolean(L, -1))
        return 1;
    lua_pop(L, 1);

    lua_getfield(L, lua_upvalueindex(1), "preload"); // 3
    if (lua_istable(L, 3))
        lua_getfield(L, 3, name);
    else
        lua_pushnil(L);
    if (lua_isnil(L, 4))
    {
        lua_settop(L, 3);
        lua_getfield(L, lua_upvalueindex(1), "path"); // 4
        const char* path = lua_tostring(L, 4);
        if (path == NULL)
            luaL_error(L, "'package.path' must be a string");

        lua_pushfstring(L, "module '%s' not found:\n\tno field package.preload['%s']", name, name); // 5
        lua_pushnil(L); // 6
        pushReplaced(L, name, '.', "/"); // 7
        while (*path)
        {
            const char* end = strchr(path, ';');
            size_t length = end ? (size_t)(end - path) : strlen(path);
            lua_pushlstring(L, path, length); // 8
            pushReplaced(L, lua_tostring(L, 8), '?', lua_tostring(L, 7)); // 9
            const char* filename = lua_tostring(L, 9);
            if (length > 0 && exists(filename))
            {
                if (loadFile(L, filename) != 0)
                    luaL_error(L, "error loading module '%s' from file '%s':\n\t%s", name, filename, lua_tostring(L, -1));
                lua_replace(L, 6);
                lua_settop(L, 6);
                break;
            }
            if (length > 0)
            {
                lua_pushfstring(L, "%s\n\tno file '%s'", lua_tostring(L, 5), filename);
                lua_replace(L, 5);
            }
            lua_settop(L, 7);
            path += length + (end ? 1 : 0);
        }
        if (lua_isnil(L, 6))
            luaL_error(L, "%s", lua_tostring(L, 5));
        lua_settop(L, 6);
    }

    lua_pushvalue(L, 1);
    lua_call(L, 1, 1);
    if (!lua_isnil(L, -1))
        lua_setfield(L, 2, name);
    lua_getfield(L, 2, name);
    if (lua_isnil(L, -1))
    {
        lua_pushboolean(L, 1);
        lua_pushvalue(L, -1);
        lua_setfield(L, 2, name);
    }
    return 1;
}

static int package_seeall(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    if (!lua_getmetatable(L, 1))
    {
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setmetatable(L, 1);
    }
    lua_pushvalue(L, LUA_GLOBALSINDEX);
    lua_setfield(L, -2, "__index");
    return 0;
}

static void openPackage(lua_State* L)
{
    lua_newtable(L);
#if defined(_WIN32)
    lua_pushstring(L, "\\\n;\n?\n!\n-\n");
#else
    lua_pushstring(L, "/\n;\n?\n!\n-\n");
#endif
    lua_setfield(L, -2, "config");
    lua_pushstring(L, "./?.lua;./?.luau;./?/init.lua;./?/init.luau");
    lua_setfield(L, -2, "path");
    lua_pushstring(L, ""); // C modules are made for Lua, not for Luau
    lua_setfield(L, -2, "cpath");
    lua_newtable(L);
    lua_setfield(L, -2, "preload");
    lua_pushcfunction(L, package_seeall, "seeall");
    lua_setfield(L, -2, "seeall");

    lua_newtable(L);
    static const char* const libraries[] = {"string", "table", "math", "os", "io", "debug", "coroutine", "bit", "bit32", "jit", "utf8", "buffer", "vector", "package"};
    lua_pushvalue(L, -2);
    lua_setglobal(L, "package");
    for (const char* library : libraries)
    {
        lua_getglobal(L, library);
        lua_setfield(L, -2, library);
    }
    lua_pushvalue(L, LUA_GLOBALSINDEX);
    lua_setfield(L, -2, "_G");
    lua_setfield(L, -2, "loaded");

    lua_getglobal(L, "require"); // with its folder and aliases, if Require was opened
#ifndef HXLUAU_DISABLE_REQUIRE
    if (lua_isnil(L, -1))
    {
        lua_pop(L, 1);
        hxluau_push_require(L, NULL);
    }
#endif
    lua_pushcclosure(L, base_require, "require", 2);
    lua_setglobal(L, "require");
}

// ---------------------------------------------------------------- jit

static int jit_nothing(lua_State* L)
{
    return 0;
}

static int jit_status(lua_State* L)
{
    lua_pushboolean(L, 0);
    return 1;
}

static void openJit(lua_State* L)
{
    lua_newtable(L);
#if defined(_WIN32)
    lua_pushstring(L, "Windows");
#elif defined(__APPLE__)
    lua_pushstring(L, "OSX");
#elif defined(__linux__)
    lua_pushstring(L, "Linux");
#else
    lua_pushstring(L, "Other");
#endif
    lua_setfield(L, -2, "os");
#if defined(__x86_64__) || defined(_M_X64)
    lua_pushstring(L, "x64");
#elif defined(__aarch64__) || defined(_M_ARM64)
    lua_pushstring(L, "arm64");
#elif defined(__arm__) || defined(_M_ARM)
    lua_pushstring(L, "arm");
#elif defined(__i386__) || defined(_M_IX86)
    lua_pushstring(L, "x86");
#else
    lua_pushstring(L, "wasm");
#endif
    lua_setfield(L, -2, "arch");
    lua_pushfstring(L, "Luau %s", hxluau_version_string());
    lua_setfield(L, -2, "version");
    lua_pushinteger(L, 20100); // the LuaJIT these libraries follow
    lua_setfield(L, -2, "version_num");
    for (const char* name : {"on", "off", "flush"})
    {
        lua_pushcfunction(L, jit_nothing, name);
        lua_setfield(L, -2, name);
    }
    lua_pushcfunction(L, jit_status, "status");
    lua_setfield(L, -2, "status");
    lua_setglobal(L, "jit");
}

static const luaL_Reg baseFunctions[] = {
    {"collectgarbage", base_collectgarbage},
    {"dofile", base_dofile},
    {"load", base_load},
    {"loadfile", base_loadfile},
    {"loadstring", base_loadstring},
    {NULL, NULL},
};

void hxluau_open_compat(lua_State* L)
{
    for (const luaL_Reg* function = baseFunctions; function->name; function++)
    {
        lua_pushcfunction(L, function->func, function->name);
        lua_setglobal(L, function->name);
    }
    luaL_register(L, "os", osFunctions);
    luaL_register(L, "debug", debugFunctions);
    luaL_register(L, "bit", bitFunctions);
    lua_pop(L, 3);
    hxluau_open_debug(L);
    openIo(L);
    openJit(L);
    openPackage(L);
}
