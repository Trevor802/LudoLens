-- Plays your own sound files through the sound system of the game, so that its volume settings, its reverb and walls
-- change them like its own sounds:
-- local sounds = require('game-sounds')
-- local sound, problem = sounds.play(file, { on = hit.object, near = 3 })     nil and the reason if this game cannot do it
-- sound.set({ volume = 0.5, pitch = 1.2, paused = true, at = { x, y, z } })   false if it has ended
-- sound.playing()   sound.stop()
-- sounds.load(file)                                                           gets it ready, so that the first time is not late
-- sounds.groups()                                                             the names that `group` can have in this game
-- sounds.close()                                                              ends all of them. Call it in onDisable
--
-- Options, the same as for Lens.play: volume, pitch, loop, paused, at, on, near, far. And:
--   walls = false     does not get dull behind walls. Without it, it does if it is somewhere in the level
--   group = 'Music'   which volume setting of the game counts. Without it: the one for effects, if there is one
--
-- What plays them: AudioSource in Unity, FMOD in Unity games that use that, and the media player of the engine in Unreal.
-- Lens.play works in every game, but knows nothing of rooms and walls:   sounds.play(file, o) or Lens.play(file, o)

local unity = pcall(Lens.class, 'UnityEngine.Object')
local metre = unity and 1 or 100
local known = { volume = 1, pitch = 1, loop = 1, paused = 1, at = 1, on = 1, near = 1, far = 1, walls = 1, group = 1 }
local later = { volume = 1, pitch = 1, paused = 1, at = 1 }
local sounds, backend, reason = {}, nil, nil
local all, timer = {}, nil

local function find()
  if backend or reason then return backend, reason end
  local why = {}
  for _, name in ipairs(unity and { 'unity-sounds', 'fmod-sounds' } or { 'unreal-sounds' }) do
    local ok, made, problem = pcall(function() return require(name)() end)
    if ok and made then backend = made return backend end
    why[#why + 1] = tostring(ok and problem or made)
  end
  reason = table.concat(why, '; ')
  return nil, reason
end

local function place(p) return { p.x or p.X or p[1], p.y or p.Y or p[2], p.z or p.Z or p[3] } end

local function check(options, allowed)
  local o = {}
  for name, value in pairs(options or {}) do
    if not allowed[name] then error('there is no option ' .. tostring(name) .. (known[name] and ' that can be changed while it plays' or ''), 3) end
    o[name] = value
  end
  if o.at and o.on then error('give either at or on', 3) end
  if o.at then o.at = place(o.at) end
  if o.volume then o.volume = math.max(0, o.volume) end
  if o.pitch then o.pitch = math.min(4, math.max(0.05, o.pitch)) end
  return o
end

local function tick()
  for one in pairs(all) do
    local ok, alive = pcall(one.update)   -- what it was on may be gone, with the sound
    if not ok or not alive then
      pcall(one.stop)
      all[one] = nil
    end
  end
end

local function readable(file)
  local f = io.open(file, 'rb')
  if f then f:close() end
  return f ~= nil
end

function sounds.play(file, options)
  local o = check(options, known)
  local by, problem = find()
  if not by then return nil, problem end
  if not readable(file) then return nil, 'cannot open ' .. file end
  o.volume, o.pitch, o.near = o.volume or 1, o.pitch or 1, o.near or 2 * metre
  o.far = math.max(o.far or math.max(50 * metre, o.near * 25), o.near * 1.01)
  o.placed = o.at ~= nil or o.on ~= nil
  o.walls = o.placed and o.walls ~= false
  local ok, one, why = pcall(by.play, file, o)
  if not ok or not one then return nil, tostring(ok and why or one) end
  all[one] = true
  if not timer then
    timer = createTimer()
    timer.Interval = 50
    timer.OnTimer = tick
  end
  local sound = {}
  function sound.playing() return all[one] ~= nil end
  function sound.stop()
    if all[one] then all[one] = nil pcall(one.stop) end
  end
  function sound.set(changes)
    local c = check(changes, later)
    if not all[one] then return false end
    if c.at and not o.at then error('this sound was not started with at', 2) end
    return (pcall(one.set, c))
  end
  return sound
end

function sounds.load(file)
  local by, problem = find()
  if not by then return nil, problem end
  if not readable(file) then return nil, 'cannot open ' .. file end
  local ok, why = pcall(by.load, file)
  if not ok then return nil, why end
  return true
end

function sounds.groups()
  local by, problem = find()
  if not by then return nil, problem end
  return by.groups()
end

function sounds.close()
  for one in pairs(all) do pcall(one.stop) end
  all = {}
  if timer then timer.destroy() timer = nil end
  if backend then pcall(backend.close) end
end

return sounds
