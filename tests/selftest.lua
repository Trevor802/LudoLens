-- Checks the script interface inside a real game. Copy it to the
-- `scripts` folder next to the programs and inject with --selftest. It only changes objects it creates.
local failures, count = 0, 0
local function check(what, ok, detail)
  count = count + 1
  if not ok then failures = failures + 1 end
  print(ok and 'ok   ' or 'WRONG', what, detail == nil and '' or detail)
end
local function attempt(what, task)
  local ok, e = xpcall(task, debug.traceback)
  if not ok then check(what, false, e) end
end
local function fails(task)
  local ok, e = pcall(task)
  return ok and '' or tostring(e)
end
local function near(a, b) return math.abs(a - b) < 1e-4 end

local GameObject = Lens.class('UnityEngine.GameObject')
local Transform = Lens.class('UnityEngine.Transform')
local Vector3 = Lens.class('UnityEngine.Vector3')
local Mathf = Lens.class('UnityEngine.Mathf')
local UnityObject = Lens.class('UnityEngine.Object')
local made = GameObject('LudoLens Lua test')
local t = made.transform

attempt('strings and text', function()
  made.name = 'Größe 测试 "x"\n'
  check('string property', made.name == 'Größe 测试 "x"\n')
  check('text of an object', tostring(made):find('GameObject') ~= nil, tostring(made))
  check('same object, same identity', made.transform == t and Lens.classof(made) == GameObject)
end)
attempt('structs', function()
  t.position = { x = 1, y = 2.5, z = -3 }
  local p = t.position
  check('struct property', p.x == 1 and p.y == 2.5 and p.z == -3, p)
  t.position = { 4, 5, 6 }
  check('struct by position', t.position.z == 6)
  check('missing field refused', fails(function() t.position = { x = 1, y = 2 } end) ~= '')
  check('static struct method', near(Vector3.Distance({ 0, 0, 0 }, { 3, 4, 0 }), 5))
  check('float shows as written', Mathf.Max(0.1, 0.05) == 0.1)
end)
attempt('overloads', function()
  check('overload by signature', Mathf['Max(Single,Single)'](1, 2) == 2)
  check('integers and reals', math.type(Mathf.Max(3, 7)) == 'integer' and Mathf.Max(1.5, 0.5) == 1.5)
  made.layer = 10 / 2
  check('a whole real number as integer', made.layer == 5)
  check('half a number refused', fails(function() t:GetChild(0.5) end) ~= '')
  check('unknown member refused', fails(function() return made.nmae end) ~= '', fails(function() return made.nmae end))
  check('unknown class refused', fails(function() Lens.class('No.Such') end) ~= '')
end)
attempt('objects as arguments', function()
  local child = GameObject('LudoLens Lua child')
  child.transform:SetParent(t)
  check('parent set', child.transform.parent == t and t.childCount == 1)
  check('GetComponent(Type)', made:GetComponent(Lens.typeof(Transform)) == t)
  check('null result', made:GetComponent(Lens.typeof(Lens.class('UnityEngine.Camera'))) == nil)
  local seen = {}
  for _, o in ipairs(Lens.instances(GameObject)) do seen[o] = true end
  check('instances', seen[made] and seen[child])
end)
attempt('arrays', function()
  local all = made:GetComponents(Lens.typeof(Transform))
  local n = 0
  for i, c in pairs(all) do n = n + 1 check('pairs', i == 0 and c == t) end
  check('array', #all == 1 and n == 1 and all[0] == t and fails(function() return all[1] end) ~= '')
  check('ipairs refused', fails(function() ipairs(all) end) ~= '')
  all[0] = nil
  check('array element written', all[0] == nil)
end)
attempt('exceptions', function()
  local text = fails(function() t:GetChild(99) end)
  check('a managed exception becomes an error', text:find('Exception') ~= nil and text:find('selftest.lua:') ~= nil, text:match('[^\n]*'))
end)
attempt('hooks', function()
  local seen
  local h = Lens.hook(UnityObject, 'ToString()', {
    enter = function(call) seen = call.self end,
    leave = function(call) call.result = 'replaced' end,
  })
  check('result replaced', made:ToString() == 'replaced' and seen == made)
  h.remove()
  check('hook removed', made:ToString() ~= 'replaced')
  h = Lens.hook(Vector3, 'Distance', {
    enter = function(call) call.args[1].x = 100 call.args[2] = { x = 0, y = 0, z = 0 } end,
    leave = function(call) call.result = call.result + 0.5 end,
  })
  check('struct arguments changed in place', near(Vector3.Distance({ 1, 0, 0 }, { 5, 5, 5 }), 100.5))
  h.remove()
  h = Lens.hook(Vector3, 'Lerp', { leave = function(call) call.result.y = 7 end })
  local r = Vector3.Lerp({ 0, 0, 0 }, { 2, 2, 2 }, 0.5)
  check('returned struct changed', r.x == 1 and r.y == 7 and r.z == 1, r)
  h.remove()
end)
attempt('memory', function()
  local il2cpp = getAddressSafe('GameAssembly.dll')
  local dll, export = 'GameAssembly.dll', 'GameAssembly.il2cpp_init'
  if not il2cpp then dll, export = 'mono-2.0-bdwgc.dll', 'mono-2.0-bdwgc.mono_jit_init' end
  local base = getAddress(dll)
  check('module header', readBytes(base, 1) == 0x4D and readString(base, 2) == 'MZ' and getModuleSize(dll) > 0x10000)
  check('export', getAddress(export) > base)
  check('bad address', readInteger(16) == nil and writeInteger(16, 1) == false)
  local bytes = {}
  local at = getAddress(export)
  for i, b in ipairs(readBytes(at, 24, true)) do bytes[i] = string.format('%02X', b) end
  local start = getTickCount()
  local found = AOBScan(table.concat(bytes, ' '), '+X')
  local hit = false
  for i = 0, (found and found.Count or 0) - 1 do hit = hit or tonumber(found[i], 16) == at end
  check('AOBScan finds code', hit, (found and found.Count or 0) .. ' hits')
  print('speed: scan of all code', getTickCount() - start, 'ms')
end)
attempt('speed', function()
  local start = getTickCount()
  for _ = 1, 2000 do local _ = t.childCount end
  local reads = getTickCount() - start
  local h = Lens.hook(Vector3, 'Distance', function() end)
  start = getTickCount()
  for _ = 1, 2000 do Vector3.Distance({ 0, 0, 0 }, { 1, 1, 1 }) end
  print('speed: 2000 property reads', reads, 'ms, 2000 hooked calls', getTickCount() - start, 'ms')
  h.remove()
end)

attempt('ref and out parameters', function()
  local Int32 = Lens.class('System.Int32')
  local good, number = Int32.TryParse('42')
  check('out parameter', good == true and number == 42, number)
  good, number = Int32.TryParse('x')
  check('out parameter after a failure', good == false and number == 0, number)
  local value, speed = Mathf['SmoothDamp(Single,Single,Single&,Single,Single,Single)'](0, 10, 0.5, 0.3, 100, 0.02)
  check('ref parameter', near(value, 0.088325) and near(speed, 8.160038), speed)
  check('out parameters are not passed', fails(function() Int32.TryParse('42', 0) end):find('&') ~= nil)
end)

local ticks, timer = 0, createTimer()
timer.Interval = 20
timer.OnTimer = function()
  ticks = ticks + 1
  if ticks < 5 then return end
  timer.destroy()
  UnityObject['Destroy(UnityEngine.Object)'](made)
  createTimer(200, function()
    local left = false
    for _, o in ipairs(Lens.instances(GameObject)) do left = left or tostring(o):find('LudoLens Lua') ~= nil end
    check('timers run on the main thread, and a destroyed object is noticed', inMainThread() and not left)
    print(failures > 0 and failures .. ' of ' .. count .. ' WRONG' or 'ALL ' .. count .. ' PASSED')
  end)
end
