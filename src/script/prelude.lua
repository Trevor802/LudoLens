-- Runs before every Lua script. See docs/scripting.md for the interface.
-- `native` holds the functions of src/script/lua_script.cpp and lua_memory.cpp.
local native = ...
local unpack, floor = table.unpack, math.floor

-- ---- output ----
local function show(v, depth)
  if type(v) == 'string' and depth > 0 then return (string.format('%q', v):gsub('\\\n', '\\n')) end
  if type(v) ~= 'table' then return tostring(v) end
  local meta = getmetatable(v)
  if type(meta) == 'table' and meta.__tostring then return tostring(v) end
  if depth >= 4 then return '{...}' end
  local parts, names, length = {}, {}, #v
  for i = 1, math.min(length, 50) do parts[i] = show(v[i], depth + 1) end
  for k in next, v do
    if not (math.type(k) == 'integer' and k >= 1 and k <= length) then names[#names + 1] = k end
  end
  table.sort(names, function(a, b) return tostring(a) < tostring(b) end)
  for i = 1, math.min(#names, 50) do
    local k = names[i]
    parts[#parts + 1] = (type(k) == 'string' and k or '[' .. show(k, depth + 1) .. ']') .. ' = ' .. show(v[k], depth + 1)
  end
  if length > 50 or #names > 50 then parts[#parts + 1] = '...' end
  return '{' .. table.concat(parts, ', ') .. '}'
end

local function writer(level)
  return function(...)
    local parts = table.pack(...)
    for i = 1, parts.n do parts[i] = show(parts[i], 0) end
    native.log(level, table.concat(parts, ' '))
  end
end
print = writer(0)
showMessage = writer(1) -- a real message box would stop the game

local function try(f, ...)
  local ok, problem = xpcall(f, native.trace, ...)
  if not ok then native.log(2, problem) end
end

-- ---- hooks ----
function Lens.hook(class, method, handlers)
  if type(handlers) == 'function' then handlers = { enter = handlers } end
  if type(handlers) ~= 'table' or not (handlers.enter or handlers.leave) then
    error('Lens.hook needs a function, or a table with enter and/or leave', 2)
  end
  local id = native.hook(class, method, handlers.enter, handlers.leave)
  local function remove()
    if id then native.unhook(id) end
    id = nil
  end
  return { remove = remove, destroy = remove }
end

-- ---- events ----
-- In Unity, what listens is a delegate: an object and one of its methods. A UnityEvent of our own that nobody else knows serves
-- as the object, with its method Invoke, which is hooked. So the game's event has a listener like all others, and one that stays
-- behind would only invoke an event without listeners.
local listeners = {}
local any = 60 -- BindingFlags: Instance, Static, Public, NonPublic

local function make_delegate(kind, like, f)
  -- Old versions of Unity have only patterns of events with arguments, and games of IL2CPP lack the code for some.
  local function cannot(problem)
    error('this event cannot have a listener in this game; hook a method that it calls, or that raises it (' .. tostring(problem):match('^[^\n]*') .. ')', 0)
  end
  local invoke = kind['GetMethod(String)'](kind, 'Invoke')
  if invoke.ReturnType.FullName ~= 'System.Void' then error('listeners of this event have to return something', 0) end
  local types, names, given = {}, {}, invoke:GetParameters()
  for i, p in pairs(given) do
    types[i + 1] = p.ParameterType
    names[i + 1] = p.ParameterType.FullName
  end
  if not like then
    if #types == 0 then like = Lens.typeof(Lens.class('UnityEngine.Events.UnityEvent'))
    else like = Lens.typeof(Lens.class('UnityEngine.Events.UnityEvent`' .. #types)):MakeGenericType(types) end
  end
  local created, own = pcall(function() return Lens.class('System.Activator')['CreateInstance(Type)'](like) end)
  if not created then cannot(own) end
  local class = Lens.classof(own)
  local function heard(call)
    if call.self == own then f(unpack(call.args, 1, call.args.n)) end
  end
  -- Old versions of Unity have a second Invoke. The names of generic types are written differently, but there it is not needed.
  local hooked, hook = pcall(Lens.hook, class, 'Invoke(' .. table.concat(names, ',') .. ')', heard)
  if not hooked then hooked, hook = pcall(Lens.hook, class, 'Invoke', heard) end
  if not hooked then cannot(hook) end
  local made, delegate = pcall(function()
    return Lens.class('System.Delegate')['CreateDelegate(Type,Object,MethodInfo)'](kind, own, like['GetMethod(String,Type[])'](like, 'Invoke', types))
  end)
  if not made then
    hook.remove()
    cannot(delegate)
  end
  return delegate, function() hook.remove(); own = nil end
end

-- What reflection has under a name, also if a base class keeps it private.
local function reflected(type, how, name)
  while type do
    local found = type[how .. '(String,BindingFlags)'](type, name, any)
    if found then return found end
    type = type.BaseType
  end
end

local function has(object, name)
  local ok, value = pcall(function() return object[name] end)
  return ok and value ~= nil
end

local function listen(object, name, f)
  local static = getmetatable(object) == 'lens.class'
  local type = Lens.typeof(static and object or Lens.classof(object))
  local function call(method, value)
    if static then object[method](value) else object[method](object, value) end
  end
  if has(object, 'add_' .. name) then -- an event of C#
    local delegate, release = make_delegate(reflected(type, 'GetMethod', 'add_' .. name):GetParameters()[0].ParameterType, nil, f)
    call('add_' .. name, delegate)
    return function() release(); call('remove_' .. name, delegate) end
  end
  local event = object[name]
  if event ~= nil and has(event, 'AddListener') then
    local like = Lens.typeof(Lens.classof(event))
    local delegate, release = make_delegate(like['GetMethod(String)'](like, 'AddListener'):GetParameters()[0].ParameterType, like, f)
    event:AddListener(delegate)
    return function() release(); event:RemoveListener(delegate) end
  end
  local field = reflected(type, 'GetField', name)
  if not field or not Lens.typeof(Lens.class('System.Delegate')):IsAssignableFrom(field.FieldType) then error(name .. ' is not an event', 0) end
  local Delegate = Lens.class('System.Delegate')
  local delegate, release = make_delegate(field.FieldType, nil, f)
  object[name] = Delegate['Combine(Delegate,Delegate)'](event, delegate)
  return function() release(); object[name] = Delegate['Remove(Delegate,Delegate)'](object[name], delegate) end
end

-- Calls f with the arguments of an event of the game each time it happens, such as the click of a button.
function Lens.on(object, name, f)
  if type(object) ~= 'userdata' or type(name) ~= 'string' or type(f) ~= 'function' then error('Lens.on needs an object, the name of an event and a function', 2) end
  local stop
  if native.events then
    local id = native.listen(object, name, function(call) f(unpack(call.args, 1, call.args.n)) end)
    stop = function() native.unhook(id) end
  else
    if not inMainThread() then error('Lens.on only works on the main thread; use Lens.main', 2) end
    native.cleans()
    stop = listen(object, name, f)
  end
  local function remove()
    if not listeners[stop] then return end
    listeners[stop] = nil
    stop()
  end
  listeners[stop] = true
  return { remove = remove, destroy = remove }
end

-- Called when the script ends.
function native.leave()
  for stop in next, listeners do
    listeners[stop] = nil
    try(stop)
  end
end

-- ---- main thread and timers ----
local tasks, timers, order = {}, {}, 0

local function arm()
  local soon
  for t in next, timers do
    if not soon or t.due < soon then soon = t.due end
  end
  if soon then native.wake(math.max(0, soon - native.now())) end
end

function queue(f, ...)
  if type(f) ~= 'function' then error('a function is needed', 2) end
  local task = table.pack(...)
  task.f = f
  tasks[#tasks + 1] = task
  native.wake(0)
end
Lens.main = queue

-- Called on the main thread when wake() asked for it.
function native.run()
  local todo = tasks
  tasks = {}
  for i = 1, #todo do try(todo[i].f, unpack(todo[i], 1, todo[i].n)) end
  local now, ready = native.now(), {}
  for t in next, timers do
    if t.due <= now then ready[#ready + 1] = t end
  end
  table.sort(ready, function(a, b)
    if a.due ~= b.due then return a.due < b.due end
    return a.order < b.order
  end)
  for i = 1, #ready do
    local t = ready[i]
    if timers[t] then -- not stopped by one that ran before it
      if t.once then
        timers[t] = nil
        t.enabled = false
      else
        t.due = native.now() + math.max(1, t.interval)
      end
      try(t.f, unpack(t.args, 1, t.args.n))
    end
  end
  arm()
end

-- Cheat Engine's objects have properties, and get/set functions that take a dot or a colon.
local function object(properties, functions)
  local self = {}
  local all, known = {}, {}
  for name, f in next, functions do
    all[name:lower()] = function(a, ...)
      if a == self then return f(...) end
      return f(a, ...)
    end
  end
  for name, p in next, properties do
    all['get' .. name:lower()] = function() return p.get() end
    all['set' .. name:lower()] = function(a, b)
      if a == self then a = b end
      p.set(a)
    end
    known[name:lower()] = p
  end
  return setmetatable(self, {
    __index = function(_, k)
      if type(k) ~= 'string' then return nil end
      local p = known[k:lower()]
      if p then return p.get() end
      return all[k:lower()]
    end,
    __newindex = function(_, k, v)
      local p = type(k) == 'string' and known[k:lower()]
      if p then p.set(v) else rawset(self, k, v) end
    end,
  })
end

local function make_timer(t)
  order = order + 1
  t.order = order
  local function refresh()
    if t.enabled and t.f then
      t.due = native.now() + math.max(0, t.interval)
      timers[t] = true
      arm()
    else
      timers[t] = nil
    end
  end
  local timer = object({
    Interval = { get = function() return t.interval end, set = function(v) t.interval = v; refresh() end },
    Enabled = { get = function() return t.enabled end, set = function(v) t.enabled = v and true or false; refresh() end },
    OnTimer = { get = function() return t.f end, set = function(v) t.f = v; refresh() end },
  }, { destroy = function() t.enabled = false; refresh() end })
  t.args = t.args or { timer, n = 1 }
  refresh()
  return timer
end

function createTimer(a, b, ...)
  if type(b) == 'function' then return make_timer { interval = a, f = b, args = table.pack(...), once = true, enabled = true } end
  return make_timer { interval = 1000, enabled = b == nil or b }
end

local function hotkey(down, up, repeats, ...)
  local keys, delay, held, last = ..., 100, false, 0
  if type(keys) ~= 'table' then keys = { ... } end
  if #keys == 0 then error('a hotkey needs a key', 3) end
  local timer = createTimer()
  timer.Interval = 20
  local listed
  -- For the panel, which shows what a script waits for. A key that is none is left for isKeyPressed to complain about.
  local function list(on)
    if listed then native.deaf(listed) end
    listed = nil
    if not on then return end
    local ok, id = pcall(native.listens, nil, table.unpack(keys))
    if ok then listed = id end
  end
  list(true)
  timer.OnTimer = function()
    for i = 1, #keys do
      if not isKeyPressed(keys[i]) then
        if held and up then try(up) end
        held = false
        return
      end
    end
    if held and (not repeats or native.now() - last < delay) then return end
    held, last = true, native.now()
    if down then down() end
  end
  return object({
    DelayBetweenActivate = { get = function() return delay end, set = function(v) delay = v end },
    OnHotkey = { get = function() return down end, set = function(v) down = v end },
  }, {
    getKeys = function() return keys end,
    setKeys = function(...)
      keys = type(...) == 'table' and ... or { ... }
      list(true)
    end,
    destroy = function()
      timer.destroy()
      list(false)
    end,
  })
end
function createHotkey(f, ...) return hotkey(f, nil, true, ...) end
function createHotkeyEx(down, up, ...) return hotkey(down, up, false, ...) end

-- ---- what the mouse points at ----
-- options.mode: 'click', only in click mode, when the cursor is free without the panel; or 'game', only during play. Without
-- it, always. In click mode the game gets nothing anyway, so there is nothing to block.
-- 'WheelUp' and 'WheelDown' are never down: f runs once for each step of the wheel.
function Lens.onKey(key, f, options)
  if type(f) ~= 'function' then error('a function is needed', 2) end
  local code = math.type(key) == 'integer' and key or native.key(key)
  local mode = options and options.mode
  if mode ~= nil and mode ~= 'click' and mode ~= 'game' then error("the mode is 'click' or 'game', or left out for always", 2) end
  local block = options and options.block and mode ~= 'click'
  local down = native.pressed(code) -- a key that is already down does not count
  local steps = native.turned(code) -- nil if it is not the wheel
  local timer = createTimer()
  timer.Interval = 15
  timer.OnTimer = function()
    if steps then
      local before = steps
      steps = native.turned(code)
      if mode and mode ~= native.mode() then return end
      for _ = 1, (steps - before) & 0xFFFFFFFF do
        if not timer then return end -- f has removed it
        f(Lens.pick())
      end
      return
    end
    local now = native.pressed(code)
    local fresh = now and not down
    down = now
    if fresh and (not mode or mode == native.mode()) then f(Lens.pick()) end
  end
  if block then native.hold(code, true) end
  local listed = native.listens(mode, code)
  local function remove()
    if not timer then return end
    timer.destroy()
    timer = nil
    native.deaf(listed)
    if block then native.hold(code, false) end
  end
  return { remove = remove, destroy = remove }
end

local buttons = { left = 1, right = 2, middle = 4 }
function Lens.onClick(f, options)
  local button = buttons[options and options.button or 'left']
  if not button then error('the button is one of left, right and middle', 2) end
  return Lens.onKey(button, f, options)
end

-- ---- lines in the world ----
-- Six numbers for each line: from x, y, z, to x, y, z. options.on: an object that the lines move with, and along whose axes
-- they are given; options.color: 0xRRGGBB.
function Lens.draw(lines, options)
  local id = native.draw(lines, options and options.on, options and options.color or 0x33FF59)
  local function remove()
    if id then native.undraw(id) end
    id = nil
  end
  -- set() returns false when the drawing is gone, also because its object was destroyed.
  return { set = function(other) return id ~= nil and native.redraw(id, other) end, remove = remove, destroy = remove }
end

-- ---- sounds ----
-- Plays a sound file. options: volume, pitch, loop, paused; at = a place or on = an object, for a sound in the world;
-- near and far, how far it carries; ear, an object it is heard from in place of the camera.
function Lens.play(file, options)
  local id = native.play(file, options)
  local function stop() native.silence(id) end
  return {
    set = function(changes) return native.tune(id, changes) end, -- false when it has ended
    playing = function() return native.playing(id) end,
    stop = stop, remove = stop, destroy = stop,
  }
end

-- ---- settings ----
-- Gives a table with these values, or what the user has changed them to. Setting a field keeps it for the next time, for each
-- game. Only what differs from the default is kept, so that a new version of a mod can have better defaults.
function Lens.config(defaults)
  if type(defaults) ~= 'table' then error('Lens.config needs a table with the default values', 2) end
  local values, kinds = {}, { boolean = true, number = true, string = true }
  local kept = native.remembered()
  for name, value in next, defaults do
    if type(name) ~= 'string' or not kinds[type(value)] then error('a setting has a name, and is a number, a text, true or false', 2) end
    if type(kept[name]) == type(value) then values[name] = kept[name] else values[name] = value end
  end
  local standard = {}
  for name, value in next, defaults do standard[name] = value end
  return setmetatable({}, {
    __index = values,
    __newindex = function(_, name, value)
      if values[name] == nil then error('there is no setting ' .. tostring(name) .. '; give it a default in Lens.config', 2) end
      if type(value) ~= type(standard[name]) then error('the setting ' .. name .. ' is a ' .. type(standard[name]), 2) end
      if value ~= value or value == math.huge or value == -math.huge then error('the setting ' .. name .. ' cannot be this number', 2) end
      if value == values[name] then return end
      values[name] = value
      if value == standard[name] then value = nil end
      native.remember(name, value)
    end,
    __pairs = function() return next, values end,
  })
end

-- ---- data that belongs to a save of the game ----
-- A copy that a file can hold. Tables are lists from 1 on, or have texts as keys.
local function plain(value, where, depth)
  local kind = type(value)
  if kind == 'number' and (value ~= value or value == math.huge or value == -math.huge) then error(where .. ' is no number that can be kept', 0) end
  if kind == 'boolean' or kind == 'number' or kind == 'string' then return value end
  if kind ~= 'table' then error(where .. ' is a ' .. kind .. '; only numbers, texts, true, false and tables can be kept', 0) end
  if depth > 8 then error(where .. ' is too deep, or contains itself', 0) end
  local out, length, count = {}, #value, 0
  for k, v in next, value do
    count = count + 1
    if length > 0 then
      if math.type(k) ~= 'integer' or k < 1 or k > length then error(where .. ' is a list, but also has ' .. tostring(k), 0) end
    elseif type(k) ~= 'string' then error(where .. ' has the key ' .. tostring(k) .. '; use texts, such as tostring(id), or a list without gaps', 0) end
    out[k] = plain(v, where .. (length > 0 and '[' .. k .. ']' or '.' .. k), depth + 1)
  end
  if length > 0 and count ~= length then error(where .. ' is a list with gaps', 0) end
  return out
end

-- Gives a table with these values, or with what was in it when the game was last saved. It is always that of the save that
-- is being played: it is written when the game saves and changes when the game loads. loaded(data) runs after that, and
-- when the script starts within a save.
local has_data = false
function Lens.data(defaults, loaded)
  if type(defaults) ~= 'table' or loaded ~= nil and type(loaded) ~= 'function' then error('Lens.data needs a table with the first values, and may have a function', 2) end
  if has_data then error('Lens.data can only be used once in a script; put everything into one table', 2) end
  local fine, first = pcall(plain, defaults, 'data', 1)
  if not fine then error(first, 2) end
  if #first > 0 then error('Lens.data needs names for its values', 2) end
  has_data = true
  local data, round = {}, 0
  local function fill(kept)
    for name in next, data do data[name] = nil end
    for name, value in next, plain(first, 'data', 1) do data[name] = value end
    for name, value in next, kept do data[name] = value end
  end
  local function tell()
    round = round + 1
    local mine = round
    return function() if loaded and mine == round then try(loaded, data) end end
  end

  local found, saves = pcall(require, 'game-saves')
  local follows = found and saves.follow(function(slot, new)
    local kept = native.open_data(tostring(slot))
    fill(new and {} or kept)
    return tell()
  end)
  local slot = 'shared'
  if follows then slot = saves.current() end
  fill(native.open_data(slot and tostring(slot), true))
  if slot then queue(tell()) end
  function native.gather() return plain(data, 'data', 1) end
  -- Only where the slots are not known: a backup was put back.
  function native.reread()
    fill(native.open_data('shared'))
    queue(tell())
  end
  if follows then native.watch_saves(assert(saves.place())) end
  return data
end

-- ---- memory ----
for name, f in next, native.memory do
  if name ~= 'scan' then _G[name] = f end
end

local function filter(hits, kind, parameter)
  if not kind or kind == 0 then return hits end
  local out, ending = {}, tostring(parameter):upper()
  local step = kind == 1 and tonumber(parameter, 16)
  for i = 1, #hits do
    local fits
    if step then fits = hits[i] % step == 0 else fits = string.format('%X', hits[i]):sub(-#ending) == ending end
    if fits then out[#out + 1] = hits[i] end
  end
  return out
end

-- Returns nil, or a list like Cheat Engine's: Count, and hexadecimal texts from index 0.
function AOBScan(pattern, protection, ...)
  local hits
  if type(pattern) == 'number' then
    local bytes = { pattern, protection, ... }
    for i = 1, #bytes do
      local b = math.tointeger(bytes[i])
      bytes[i] = b and b >= 0 and b <= 255 and string.format('%02X', b) or '??'
    end
    hits = native.memory.scan(table.concat(bytes, ' '))
  else
    hits = filter(native.memory.scan(pattern, protection), ...)
  end
  if #hits == 0 then return nil end
  local list = { Count = #hits }
  for i = 1, #hits do list[i - 1] = string.format('%08X', hits[i]) end
  function list.getCount() return list.Count end
  function list.getString(a, b) return list[a == list and b or a] end
  function list.destroy() end
  return list
end
function AOBScanUnique(pattern, protection, kind, parameter)
  return filter(native.memory.scan(pattern, protection, nil, (not kind or kind == 0) and 1 or nil), kind, parameter)[1]
end
function AOBScanModuleUnique(module, pattern, protection, kind, parameter)
  return filter(native.memory.scan(pattern, protection, module, (not kind or kind == 0) and 1 or nil), kind, parameter)[1]
end

function getTickCount() return floor(native.now()) end
function targetIs64Bit() return native.pointer == 8 end

for name, key in next, {
  LBUTTON = 1, RBUTTON = 2, MBUTTON = 4, XBUTTON1 = 5, XBUTTON2 = 6, BACK = 8, TAB = 9, RETURN = 13, SHIFT = 16, CONTROL = 17, MENU = 18,
  PAUSE = 19, CAPITAL = 20, ESCAPE = 27, SPACE = 32, PRIOR = 33, NEXT = 34, END = 35, HOME = 36, LEFT = 37, UP = 38, RIGHT = 39, DOWN = 40,
  SNAPSHOT = 44, INSERT = 45, DELETE = 46, LWIN = 91, RWIN = 92, APPS = 93, MULTIPLY = 106, ADD = 107, SEPARATOR = 108, SUBTRACT = 109,
  DECIMAL = 110, DIVIDE = 111, NUMLOCK = 144, SCROLL = 145, LSHIFT = 160, RSHIFT = 161, LCONTROL = 162, RCONTROL = 163, LMENU = 164, RMENU = 165,
  OEM_1 = 186, OEM_PLUS = 187, OEM_COMMA = 188, OEM_MINUS = 189, OEM_PERIOD = 190, OEM_2 = 191, OEM_3 = 192, OEM_4 = 219, OEM_5 = 220, OEM_6 = 221, OEM_7 = 222,
  GAMEPAD_A = 195, GAMEPAD_B = 196, GAMEPAD_X = 197, GAMEPAD_Y = 198, GAMEPAD_RIGHT_SHOULDER = 199,
  GAMEPAD_LEFT_SHOULDER = 200, GAMEPAD_LEFT_TRIGGER = 201, GAMEPAD_RIGHT_TRIGGER = 202, GAMEPAD_DPAD_UP = 203,
  GAMEPAD_DPAD_DOWN = 204, GAMEPAD_DPAD_LEFT = 205, GAMEPAD_DPAD_RIGHT = 206, GAMEPAD_MENU = 207, GAMEPAD_VIEW = 208,
  GAMEPAD_LEFT_THUMBSTICK_BUTTON = 209, GAMEPAD_RIGHT_THUMBSTICK_BUTTON = 210, GAMEPAD_LEFT_THUMBSTICK_UP = 211,
  GAMEPAD_LEFT_THUMBSTICK_DOWN = 212, GAMEPAD_LEFT_THUMBSTICK_RIGHT = 213, GAMEPAD_LEFT_THUMBSTICK_LEFT = 214,
  GAMEPAD_RIGHT_THUMBSTICK_UP = 215, GAMEPAD_RIGHT_THUMBSTICK_DOWN = 216, GAMEPAD_RIGHT_THUMBSTICK_RIGHT = 217,
  GAMEPAD_RIGHT_THUMBSTICK_LEFT = 218,
} do _G['VK_' .. name] = key end
for i = 0, 9 do _G['VK_' .. i], _G['VK_NUMPAD' .. i] = 48 + i, 96 + i end
for i = 65, 90 do _G['VK_' .. string.char(i)] = i end
for i = 1, 24 do _G['VK_F' .. i] = 111 + i end

-- ---- the standard library ----
-- ipairs would silently skip the first element, because the game's arrays start at 0.
local ipairs_of_lua = ipairs
function ipairs(t)
  if type(t) == 'userdata' then error('use pairs() for arrays and lists of the game; they start at 0', 2) end
  return ipairs_of_lua(t)
end
local xpcall_of_lua = xpcall
function xpcall(f, handler, ...) return xpcall_of_lua(f, native.handler(handler), ...) end
os.exit = nil          -- would end the game
os.setlocale = nil     -- would change how the agent itself reads numbers
debug.sethook = nil    -- stopping a script depends on the hook
package.loadlib, package.cpath = nil, ''  -- libraries bring their own Lua, which cannot share this one's data
package.path = ''
package.searchers = { package.searchers[1], native.searcher }
