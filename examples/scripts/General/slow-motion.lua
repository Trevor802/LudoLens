-- F6 switches slow motion on and off. Shows how to change values and put them back.

local key, speed = 'F6', 0.3
local unreal = pcall(Lens.class, 'Engine.Actor') -- the engines have different classes
local before -- the original values while it is on

local function on()
  before = {}
  if unreal then
    -- The fields of an object: object.Name. Each level has its own WorldSettings.
    for _, world in ipairs(Lens.instances(Lens.class('Engine.WorldSettings'))) do
      before[#before + 1] = { world, 'TimeDilation', world.TimeDilation }
      world.TimeDilation = speed
    end
  else
    -- Static fields and properties: Class.Name.
    local Time = Lens.class('UnityEngine.Time')
    before[1] = { Time, 'timeScale', Time.timeScale }
    Time.timeScale = speed
  end
end

local function off()
  for _, b in ipairs(before or {}) do
    pcall(function() b[1][b[2]] = b[3] end) -- the level may be gone
  end
  before = nil
end

function onEnable()
  Lens.onKey(key, function()
    if before then off() else on() end
    print('slow motion', before and 'on' or 'off')
  end)
end

function onDisable() off() end
