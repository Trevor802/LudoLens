-- N loads the Blueprint class below, even if no level has used it yet, and spawns an actor of it where the mouse points.
-- The new actors disappear when the script stops.
--
-- To find the path, search the classes in the panel: right-click a grey one, which is not loaded. Or use list-blueprints.lua.
-- Loading may stop the game for a moment, as it brings the meshes and sounds along.
-- Some actors need others that only their own level has, and do nothing elsewhere.

local classPath = '/Game/Folder/BP_Name.BP_Name_C'
local key = 'N'

local System = Lens.class('Engine.KismetSystemLibrary')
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

    -- 1. Load the class. This takes no time if it is loaded already. Do it each time: the engine unloads what nobody uses.
    local class = System.LoadClassAsset_Blocking(classPath)
    if not class then return print('there is no class ' .. classPath) end

    -- 2. Make the object. For classes that are not actors it is Statics.SpawnObject(class, owner) instead.
    local transform = hit.object:GetTransform()       -- of any actor, to get a value of the right kind
    local p = hit.point
    transform.Translation = { X = p.X, Y = p.Y, Z = p.Z + 100 }     -- centimetres
    transform.Rotation = { X = 0, Y = 0, Z = 0, W = 1 }
    transform.Scale3D = { X = 1, Y = 1, Z = 1 }
    local always = 1                                  -- even if something is in the way
    local actor = call('BeginDeferredActorSpawnFromClass', hit.object, class, transform, always, nil)
    if not actor then return print('the game did not spawn it') end
    call('FinishSpawningActor', actor, transform)
    spawned[#spawned + 1] = actor

    -- 3. Use it.
    pcall(function() actor:SpawnDefaultController() end)            -- characters stand still without one
    print('spawned:', actor)
  end)
end

function onDisable()
  for _, actor in ipairs(spawned) do pcall(function() actor:K2_DestroyActor() end) end
end
