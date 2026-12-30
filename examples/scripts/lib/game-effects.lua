-- Shows particle effects that the game has: smoke, sparks, explosions.
-- local effects = require('game-effects')
-- effects.find('smoke')                  the names that contain this, or all of them without it
-- local effect, problem = effects.play(name, { at = hit.point, size = 2 })     nil and the reason if there is none like that
-- effect.stop()                          nothing new comes out; what is there fades away
-- effect.remove()                        gone at once
-- effect.playing()
-- effects.close()                        removes all of them. Call it in onDisable
--
-- Options: at, or `on` for an object that it moves with; size, 1 as the game has it; turn, in degrees around the upward axis;
-- seconds, after which it stops. Without it, some end by themselves and others go on until they are stopped.
-- An effect on an object ends with it.
--
-- Unity: those of the level, and those that it keeps ready. Unreal: also those that are not loaded, if the game has a list
-- of its files. Other levels have others. For particles of your own see particles.lua.

local unity = pcall(Lens.class, 'UnityEngine.Object')
local by = require(unity and 'unity-effects' or 'unreal-effects')
local known = { at = 1, on = 1, size = 1, turn = 1, seconds = 1 }
local effects, all, timer = {}, {}, nil

local function tick()
  for one in pairs(all) do
    local ok, alive = pcall(one.playing)
    if ok and alive and one.ends and getTickCount() >= one.ends then
      one.ends = nil
      pcall(one.stop)
    elseif not ok or not alive then
      all[one] = nil
      pcall(one.remove)
    end
  end
end

function effects.find(text)
  local names = {}
  for name in pairs(by.all()) do
    if not text or name:lower():find(text:lower(), 1, true) then names[#names + 1] = name end
  end
  table.sort(names)
  return names
end

function effects.play(name, options)
  local o = {}
  for k, v in pairs(options or {}) do
    if not known[k] then error('there is no option ' .. tostring(k), 2) end
    o[k] = v
  end
  if (o.at == nil) == (o.on == nil) then error('give either at or on', 2) end
  if o.at then o.at = { o.at.x or o.at.X or o.at[1], o.at.y or o.at.Y or o.at[2], o.at.z or o.at.Z or o.at[3] } end
  o.size, o.turn = o.size or 1, o.turn or 0
  local ok, one, problem = pcall(by.play, name, o)
  if not ok or not one then return nil, tostring(ok and problem or one) end
  one.ends = o.seconds and getTickCount() + o.seconds * 1000
  all[one] = true
  if not timer then
    timer = createTimer()
    timer.Interval = 100
    timer.OnTimer = tick
  end
  local effect = { object = one.object }
  function effect.playing() return all[one] ~= nil end
  function effect.stop() return all[one] ~= nil and (pcall(one.stop)) end
  function effect.remove()
    if all[one] then all[one] = nil pcall(one.remove) end
  end
  return effect
end

function effects.close()
  for one in pairs(all) do pcall(one.remove) end
  all = {}
  if timer then timer.destroy() timer = nil end
end

return effects
