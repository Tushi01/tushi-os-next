-- Lua self-test executed by the real Lua 5.4.8 interpreter
-- (musl static) inside Tushi OS NEXT: /bin/lua with this file
-- as argv[1] (/usr/share/lua/selftest.lua in the disk image).
-- Every check asserts; a failure raises and lua exits nonzero
-- without the marker. Success prints LUA-APP-OK, exit 51.
local function check(cond, name)
  if not cond then error("LUA-FAIL " .. name, 2) end
end

print(_VERSION) -- "Lua 5.4"
check(_VERSION == "Lua 5.4", "version")

-- string library: format, find, gsub, pattern captures, rep
check(string.format("%d-%s-%.2f", 42, "tushi", 3.14159)
      == "42-tushi-3.14", "string.format")
local a, b = string.match("key=1234", "(%w+)=(%d+)")
check(a == "key" and b == "1234", "string.match")
check(string.gsub("aaa bbb", "a", "x") == "xxx bbb", "string.gsub")
check(#string.rep("ab", 500) == 1000, "string.rep")
check(string.upper("tushi") == "TUSHI", "string.upper")

-- table library + sort with comparator, concat, pack/unpack
local t = {}
for i = 1, 100 do t[i] = 101 - i end
table.sort(t)
check(t[1] == 1 and t[100] == 100, "table.sort")
check(table.concat({"a", "b", "c"}, "-") == "a-b-c",
      "table.concat")
local p = table.pack(1, nil, 3)
check(p.n == 3 and p[3] == 3, "table.pack")

-- math library (musl libm): trig, sqrt, floor, random, integer ops
check(math.abs(math.sin(0)) < 1e-12, "math.sin")
check(math.sqrt(144) == 12, "math.sqrt")
check(math.floor(3.7) == 3 and math.ceil(3.2) == 4, "math.floor")
check((7 // 2) == 3 and (7 % 2) == 1, "integer division")
check((1 << 10) == 1024, "bitwise shift")
math.randomseed(12345)
local r = math.random(1, 1000000)
check(r >= 1 and r <= 1000000, "math.random")

-- closures, metatables, coroutines, error handling
local counter = (function() local n = 0
  return function() n = n + 1 return n end end)()
check(counter() == 1 and counter() == 2, "closure")
local mt = {__add = function(x, y) return x.v + y.v end}
check(setmetatable({v = 20}, mt) + setmetatable({v = 22}, mt)
      == 42, "metatable __add")
local co = coroutine.create(function(x)
  local y = coroutine.yield(x + 1) return y * 2 end)
local ok, v = coroutine.resume(co, 10)
check(ok and v == 11, "coroutine yield")
ok, v = coroutine.resume(co, 21)
check(ok and v == 42, "coroutine resume")
check(not pcall(function() error("boom") end), "pcall error")

-- utf8 library
check(utf8.len("tushi") == 5, "utf8.len")
check(utf8.codepoint("A") == 65, "utf8.codepoint")

-- io library on TushiFS: write, seek, read back, lines
local home = os.getenv("HOME") or "/home"
local path = home .. "/lua-selftest.txt"
local f = assert(io.open(path, "w+"))
f:write("line1\nline2\n", string.rep("x", 4096), "\n")
f:flush()
check(f:seek("set", 0) == 0, "io seek")
check(f:read("l") == "line1", "io read line1")
check(f:read("l") == "line2", "io read line2")
check(#f:read("l") == 4096, "io read long line")
f:close()
local n = 0
for _ in io.lines(path) do n = n + 1 end
check(n == 3, "io.lines")
check(os.remove(path), "os.remove")
check(io.open(path, "r") == nil, "io.open missing is nil")

-- os library: getenv, time/date roundtrip, clock, difftime
check(os.getenv("HOME") ~= nil, "os.getenv HOME")
local now = os.time()
check(now > 0, "os.time")
local dt = os.date("!*t", now)
check(dt.year >= 2025 and dt.month >= 1 and dt.month <= 12,
      "os.date")
check(os.difftime(now + 60, now) == 60, "os.difftime")
local c0 = os.clock()
local s = 0
for i = 1, 200000 do s = s + i end
check(s == 20000100000, "loop sum")
check(os.clock() >= c0, "os.clock")

print("LUA-APP-OK")
os.exit(51)
