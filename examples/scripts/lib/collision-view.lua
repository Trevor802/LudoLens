-- Draws the shapes that a game uses for collisions, for unity-shapes.lua and unreal-shapes.lua, which know how to read them.
-- local view = require('collision-view')(reader)
-- view.toggle(object)   shows the shapes of an object, or hides them again. Returns true and how many it has, or false
-- view.around(radius, kinds)   shows everything that near to the camera, as it moves; nil ends it. kinds, such as { zone = true },
--                       are those to show, or else all: 'still', 'loose' and 'zone', as below
-- view.remove()         hides everything
--
-- What a reader has:
--   near(radius)        a list of colliders around the camera
--   of(object)          a list of the colliders of an object
--   key(collider)       something that tells it apart from others
--   read(collider)      its shapes: a list of { lines, on = object they move with, kind = 'still', 'loose' or 'zone', rough = only a box
--                       around it is known, now = function that returns the lines of this moment, if they change by themselves }

local colors = { still = 0x40C0FF, loose = 0xFF9030, zone = 0xFFE040 }
local rough = 0xB0B0B0
local budget, most = 4, 400   -- milliseconds of each step to spend on what is new; colliders at a time
local moving = 2              -- milliseconds of each step to spend on those that change by themselves
local rest = 30               -- reading the others again, as shapes can change, is followed by a pause that many times as long

return function(reader)
  local view = {}
  local objects, radius, kinds = {}, nil, nil   -- what is asked for: objects by key
  local shown, wanted = {}, {}        -- what is drawn, by key; what should be, in order
  local at, turn = 0, 0               -- which one is next to be read again, and to change
  local timer, listed, pause, again = nil, 0, 0, 0

  local function drop(key)
    for _, d in ipairs(shown[key]) do d.drawing.remove() end
    shown[key] = nil
  end

  local function read(key, collider, only)
    local ok, all = pcall(reader.read, collider)
    local shapes = {}
    for _, s in ipairs(ok and all or {}) do   -- not ok: destroyed meanwhile
      if not only or only[s.kind] then shapes[#shapes + 1] = s end
    end
    local old = shown[key]
    local fits = old and #old == #shapes
    for i, s in ipairs(shapes) do fits = fits and old[i].kind == s.kind and old[i].rough == s.rough end
    if fits then
      for i, s in ipairs(shapes) do
        fits = old[i].drawing.set(s[1]) and fits
        old[i].now = s.now
      end
      if fits then return end
    end
    if old then drop(key) end
    local fresh = {}
    for i, s in ipairs(shapes) do
      fresh[i] = { drawing = Lens.draw(s[1], { on = s.on, color = s.rough and rough or colors[s.kind] }), kind = s.kind, rough = s.rough, now = s.now }
    end
    shown[key] = fresh
  end

  local function list()
    local from = os.clock()
    local found = {}
    wanted = {}
    local function want(colliders, only)
      for _, c in ipairs(colliders) do
        local key = reader.key(c)
        if not found[key] and #wanted < most then
          found[key] = true
          wanted[#wanted + 1] = { key, c, only }
        end
      end
    end
    for key, object in pairs(objects) do
      local ok, colliders = pcall(reader.of, object)
      if ok then want(colliders) else objects[key] = nil end   -- destroyed
    end
    if radius then want(reader.near(radius), kinds) end
    for key in pairs(shown) do if not found[key] then drop(key) end end
    listed, pause = getTickCount(), math.max(500, (os.clock() - from) * 1000 * rest)
  end

  local function step()
    if getTickCount() - listed > pause then list() end
    local start = os.clock()
    for _, w in ipairs(wanted) do   -- what is new comes first
      if (os.clock() - start) * 1000 > budget then break end
      if not shown[w[1]] then read(w[1], w[2], w[3]) end
    end
    if #wanted > 0 and getTickCount() >= again then
      local from = os.clock()
      for _ = 1, math.min(#wanted, 10) do
        at = at % #wanted + 1
        read(table.unpack(wanted[at], 1, 3))
        if (os.clock() - from) * 1000 > 1 then break end
      end
      again = getTickCount() + (os.clock() - from) * 1000 * rest
    end
    start = os.clock()
    for _ = 1, #wanted do   -- those that change by themselves take turns
      if (os.clock() - start) * 1000 > moving then break end
      turn = turn % #wanted + 1
      for _, s in ipairs(shown[wanted[turn][1]] or {}) do
        if s.now then
          local ok, now = pcall(s.now)
          if ok then s.drawing.set(now) end
        end
      end
    end
  end

  local function update()
    if not radius and next(objects) == nil then
      if timer then timer.destroy() timer = nil end
      for key in pairs(shown) do drop(key) end
      return
    end
    list()
    if timer then return end
    timer = createTimer()
    timer.Interval = 30
    timer.OnTimer = function()
      local ok, problem = pcall(step)
      if not ok then
        view.remove()
        print('the shapes cannot be shown: ' .. tostring(problem))
      end
    end
  end

  function view.toggle(object)
    local key = reader.key(object)
    if objects[key] then
      objects[key] = nil
      update()
      return false
    end
    objects[key] = object
    update()
    return true, #reader.of(object)
  end

  function view.around(distance, only)
    radius, kinds = distance, only
    for key in pairs(shown) do drop(key) end
    update()
  end

  function view.remove()
    objects, radius, kinds = {}, nil, nil
    update()
  end

  function view.count()   -- for tests: colliders and lines
    local n, m = 0, 0
    for _, shapes in pairs(shown) do n, m = n + 1, m + #shapes end
    return n, m, #wanted
  end

  return view
end
