-- B spawns an actor of the class below where the mouse points. The new actors disappear when the script stops.
--
-- To find a class, search for it in the panel, right-click it and choose "Copy name". Classes made with Blueprints
-- end in _C. They are only there once the game has loaded them,
-- often along with a level that uses them. load-and-spawn.lua loads them itself.

local className = 'Engine.PointLight'
local key = 'B'

local Statics = Lens.class('Engine.GameplayStatics')
local spawned = {}

-- Newer versions of the engine want one more argument at the end: how to combine the scale (1: multiply).
local function call(name, ...)
  local arguments = table.pack(...)
  local ok, result = pcall(Statics[name], ...)
  if not ok then
    arguments[arguments.n + 1] = 1
    ok, result = pcall(Statics[name], table.unpack(arguments, 1, arguments.n + 1))
  end
  if not ok then error(result, 0) end
  return result
end

function onEnable()
  Lens.onKey(key, function(hit)
    if not hit then return end
    local transform = hit.object:GetTransform()       -- of any actor, to get a value of the right kind
    local p = hit.point
    transform.Translation = { X = p.X, Y = p.Y, Z = p.Z + 100 }     -- centimetres
    transform.Rotation = { X = 0, Y = 0, Z = 0, W = 1 }
    transform.Scale3D = { X = 1, Y = 1, Z = 1 }

    local class = Lens.typeof(Lens.class(className))
    local always = 1                                  -- even if something is in the way
    local actor = call('BeginDeferredActorSpawnFromClass', hit.object, class, transform, always, nil)
    if not actor then return print('the game did not spawn it') end
    -- Fields that the actor needs from the start can be set here, before its Blueprint begins to run.
    call('FinishSpawningActor', actor, transform)
    spawned[#spawned + 1] = actor

    -- Its fields and methods are in the panel as well: right-click one to copy it.
    print('spawned:', actor)
  end)
end

function onDisable()
  for _, actor in ipairs(spawned) do pcall(function() actor:K2_DestroyActor() end) end
end
