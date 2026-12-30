package hxluau;

#if !cpp
#error 'Luau supports only C++ target platforms.'
#end
import hxluau.Types;

/**
 * What Lua 5.1 and LuaJIT have and Luau leaves out, for scripts made for them: `io`, `package`, `bit`,
 * the rest of `os` and `debug`, `collectgarbage`, `loadstring`, `load`, `loadfile`, `dofile` and `require`.
 *
 * Scripts can then open files and start programs, so only use it for scripts you trust.
 * ```
 * var vm = LuaL.newstate();
 * LuaL.openlibs(vm);
 * Compat.open(vm);
 * LuaL.dostring(vm, 'for line in io.lines("notes.txt") do print(line) end');
 * ```
 */
@:buildXml('<include name="${haxelib:hxluau}/project/Build.xml" />')
@:include('lua.h')
@:include('lualib.h')
@:include('HxCompat.h')
@:unreflective
extern class Compat
{
	/**
	 * Opens the libraries. Call it after `LuaL.openlibs`.
	 * `require` finds modules by `package.path`, and gives `"./module"` and `"@alias/module"` to `Require`.
	 * @param L Lua state.
	 */
	@:native('hxluau_open_compat')
	static function open(L:cpp.RawPointer<Lua_State>):Void;
}
