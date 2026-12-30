-- A slider for the speed of the game, right here in the panel. Shows own controls, settings that are kept, and keys the user can change.

-- What the user sets is kept for each game. A setting is a number, a text, true or false.
local config = Lens.config { speed = 0.3, key = VK_F6, on = false }

local unreal = pcall(Lens.class, 'Engine.Actor') -- the engines have different classes
local before -- the original values while it is on
local hotkey

local function off()
  for _, b in ipairs(before or {}) do
    pcall(function() b[1][b[2]] = b[3] end) -- the level may be gone
  end
  before = nil
end

local function set(object, field)
  before[#before + 1] = { object, field, object[field] }
  object[field] = config.speed
end

local function apply()
  off()
  if not config.on then return end
  before = {}
  if unreal then
    for _, world in ipairs(Lens.instances(Lens.class('Engine.WorldSettings'))) do set(world, 'TimeDilation') end
  else
    set(Lens.class('UnityEngine.Time'), 'timeScale')
  end
end

function onEnable()
  hotkey = createHotkeyEx(function()
    config.on = not config.on
    apply()
  end, nil, config.key)
  apply()
end

function onDisable() off() end

-- Draws the controls again and again while they can be seen, with Dear ImGui. It runs beside the game and cannot use it:
-- queue() hands a function to the game's own thread.
function onDraw()
  local moved, ticked, other
  config.speed, moved = ImGui.SliderFloat('Speed', config.speed, 0.05, 3)
  config.on, ticked = ImGui.Checkbox('On', config.on)
  config.key, other = ImGui.KeyButton('Key to switch it', config.key)
  if moved or ticked then queue(apply) end
  if other then hotkey.setKeys(config.key) end
end
