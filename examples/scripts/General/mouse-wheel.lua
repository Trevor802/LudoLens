-- Hold Ctrl and turn the mouse wheel to make the game faster or slower. Shows how to use the wheel.

local step = 1.25 -- how much each step of the wheel changes
local unreal = pcall(Lens.class, 'Engine.Actor') -- the engines have different classes
local speed = 1
local before -- the original values, once something was changed

local function set(object, field)
  before[#before + 1] = { object, field, object[field] }
  object[field] = object[field] * speed
end

local function off()
  for _, b in ipairs(before or {}) do
    pcall(function() b[1][b[2]] = b[3] end) -- the level may be gone
  end
  before = nil
end

local function change(factor)
  if not isKeyPressed(VK_CONTROL) then return end -- the wheel alone stays with the game
  speed = math.max(0.1, math.min(speed * factor, 5))
  if math.abs(speed - 1) < 0.01 then speed = 1 end
  off()
  before = {}
  if unreal then
    for _, world in ipairs(Lens.instances(Lens.class('Engine.WorldSettings'))) do set(world, 'TimeDilation') end
  else
    set(Lens.class('UnityEngine.Time'), 'timeScale')
  end
  print(string.format('speed %.2f', speed))
end

function onEnable()
  -- Each step of the wheel calls the function once. { block = true } would keep that direction from the game.
  Lens.onKey('WheelUp', function() change(step) end)
  Lens.onKey('WheelDown', function() change(1 / step) end)
end

function onDisable() off() end
