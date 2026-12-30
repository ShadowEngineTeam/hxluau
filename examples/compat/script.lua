-- LuaJIT gives the same results: luajit script.lua
local name = os.tmpname()

local file = assert(io.open(name, 'wb'))
file:write('first\n', 12, ' 0x10 rest\n', '\0\255')
file:close()

file = assert(io.open(name, 'rb'))
assert(file:read('*l') == 'first')
assert(file:read('*n') == 12)
assert(file:read(6) == ' 0x10 ')
assert(file:read('*a') == 'rest\n\0\255')
assert(file:read('*l') == nil)
assert(file:seek('set', 2) == 2 and file:read(3) == 'rst')
file:close()
assert(io.type(file) == 'closed file')

local count = 0
for line in io.lines(name) do count = count + 1 end
assert(count >= 2) -- LuaJIT leaves out the last line, as it starts with a zero byte
assert(os.remove(name))
local missing, problem, code = io.open(name)
assert(missing == nil and problem == name..': No such file or directory' and code == 2)

assert(bit.band(0xff, -1) == 255 and bit.lshift(1, 31) == -2147483648)
assert(bit.tohex(bit.bswap(0x12345678)) == '78563412' and bit.tobit(2.5) == 2)

assert(loadstring('return 1 + ...')(2) == 3)
assert(select(2, loadstring('x =', '=chunk')):find('^chunk:1:'))
package.preload.greeting = function(module) return module..' loaded' end
assert(require('greeting') == 'greeting loaded' and package.loaded.greeting == require('greeting'))
assert(not pcall(require, 'not.there'))

assert(loadstring(string.dump(function(a, b) return a + b end))(3, 4) == 7)
assert(not pcall(string.dump, print))

if jit.off then jit.off() end -- LuaJIT calls no hooks from compiled code
debug.sethook(function() error('too long', 0) end, '', 1000)
local ok, why = pcall(function() while true do end end)
debug.sethook()
assert(not ok and why == 'too long' and debug.gethook() == nil)

local info = debug.getinfo(1, 'S')
assert(info.what == 'main' and info.source == '@script.lua')
assert(collectgarbage('count') > 0 and collectgarbage() == 0)

print('All good on '..jit.os..' '..jit.arch)
