-- C remembers the actor under the mouse, V spawns another one of its class where the mouse points.
-- The new actors disappear when the script stops.
--
-- Unreal cannot copy an actor in a released game. The new one starts with the values of its class, so what was
-- changed on the original is missing, except for the mesh, which this script sets.

local copyKey, placeKey = 'C', 'V'
local Statics = Lens.class('Engine.GameplayStatics')
local original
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

-- `class` is what Lens.class or Lens.classof returns, and `world` any actor of the level.
-- `prepare` may change the actor before its Blueprint begins to run.
local function spawn(class, transform, world, prepare)
  local always = 1   -- even if something is in the way
  local actor = call('BeginDeferredActorSpawnFromClass', world, Lens.typeof(class), transform, always, nil)
  if not actor then return end
  if prepare then prepare(actor) end
  call('FinishSpawningActor', actor, transform)
  return actor
end

-- Actors placed in the level often are just a component with a mesh that was chosen in the editor.
local function copyMesh(from, to)
  local mesh = from.StaticMeshComponent.StaticMesh
  to.StaticMeshComponent:SetMobility('Movable')   -- others cannot be changed any more
  to.StaticMeshComponent:SetStaticMesh(mesh)
end

-- The position of a character is that of its middle. This is how far that is above its feet, and 0 for others.
local function feet(actor)
  local ok, height = pcall(function() return actor.CapsuleComponent:GetScaledCapsuleHalfHeight() end)
  return ok and height or 0
end

function onEnable()
  Lens.onKey(copyKey, function(hit)
    if not hit then return end
    original = hit.object
    print('remembered:', original)
  end)
  Lens.onKey(placeKey, function(hit)
    if not hit or not original then return end
    local transform = original:GetTransform()
    local p = hit.point
    transform.Translation = { X = p.X, Y = p.Y, Z = p.Z + feet(original) }
    local actor = spawn(Lens.classof(original), transform, original, function(new)
      pcall(copyMesh, original, new)              -- most classes have no such component
    end)
    if not actor then return print('the game did not spawn it') end
    pcall(function() actor:SpawnDefaultController() end)   -- characters stand still without one
    spawned[#spawned + 1] = actor
    print('spawned:', actor)
  end)
end

function onDisable()
  for _, actor in ipairs(spawned) do pcall(function() actor:K2_DestroyActor() end) end
end
