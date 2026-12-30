package;

import hxluau.Compat;
import hxluau.Lua;
import hxluau.LuaL;
import hxluau.Types;

class Main
{
	public static function main():Void
	{
		final vm:cpp.RawPointer<Lua_State> = LuaL.newstate();
		LuaL.openlibs(vm);
		Compat.open(vm);

		if (LuaL.dofile(vm, "script.lua") != Lua.OK)
		{
			Sys.println("Error: " + cast(Lua.tostring(vm, -1), String));
			Sys.exit(1);
		}

		Lua.close(vm);
	}
}
