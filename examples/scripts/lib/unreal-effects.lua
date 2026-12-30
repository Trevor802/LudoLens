-- The part of game-effects.lua for Unreal: Cascade and Niagara, its two kinds of particle effects.

local by = {}
local System, Statics = Lens.class('Engine.KismetSystemLibrary'), Lens.class('Engine.GameplayStatics')
local room, paks = require('unreal-room'), require('unreal-paks')

local function find(name)
  local ok, class = pcall(Lens.class, name)
  if ok then return class end
end
local Cascade, Niagara, Spawner = find('Engine.ParticleSystem'), find('Niagara.NiagaraSystem'), find('Niagara.NiagaraFunctionLibrary')

-- The engine's list of the files of the game. It does not change. The kind of asset is a name, and since Unreal 5.1 a path.
local listed
local function files()
  if listed then return listed end
  listed = {}
  pcall(function()
    local registry = Lens.class('AssetRegistry.AssetRegistryHelpers').GetAssetRegistry()
    for _, k in ipairs { { '/Script/Engine', 'ParticleSystem' }, { '/Script/Niagara', 'NiagaraSystem' } } do
      pcall(function()
        local ok, found, list = pcall(registry.GetAssetsByClass, registry, k[2], false)
        if not ok then found, list = registry:GetAssetsByClass({ PackageName = k[1], AssetName = k[2] }, false) end
        for _, asset in pairs(found and list or {}) do listed[tostring(asset.AssetName)] = tostring(asset.PackageName) .. '.' .. tostring(asset.AssetName) end
      end)
    end
  end)
  return listed
end

-- By name: the path if it is a file, or the effect.
function by.all()
  local found = {}
  for name, path in pairs(files()) do found[name] = path end
  for _, class in pairs { Cascade, Niagara } do
    for _, effect in ipairs(Lens.instances(class)) do
      local name = System.GetObjectName(effect)
      if not name:find('^Default__') then found[name] = effect end
    end
  end
  return found
end

-- Newer versions of the engine have more arguments at the end.
local function call(f, more, ...)
  local arguments, problem = table.pack(...), nil
  for i = 0, #more do
    if i > 0 then arguments[arguments.n + 1] = more[i] arguments.n = arguments.n + 1 end
    local ok, result = pcall(f, table.unpack(arguments, 1, arguments.n))
    if ok then return result end
    problem = problem or result
  end
  error(problem, 0)
end

local known = {}
function by.play(name, o)
  local ok = known[name] and (type(known[name]) == 'string' or pcall(System.GetObjectName, known[name]))
  if not ok then known = by.all() end
  local effect = known[name]
  if type(effect) == 'string' then effect = paks.load(effect) end
  if not effect then return nil, 'the game has no effect ' .. name end
  local player = room.player()
  if not player then return nil, 'there is no player yet' end
  local at = o.at and { X = o.at[1], Y = o.at[2], Z = o.at[3] } or o.on:K2_GetActorLocation()
  local turn, size = { Pitch = 0, Yaw = o.turn, Roll = 0 }, { X = o.size, Y = o.size, Z = o.size }
  local component
  if Niagara and Lens.classof(effect) == Niagara then component = call(Spawner.SpawnSystemAtLocation, { 0, true }, player, effect, at, turn, size, true, true)
  else component = call(Statics.SpawnEmitterAtLocation, { 0, true }, player, effect, at, turn, size, true) end
  if not component then return nil, 'the engine did not show ' .. name end   -- also if it is too far away to be seen
  if o.on then
    component:SetAbsolute(false, false, false)   -- the engine makes it so that it would not move with anything
    component:K2_AttachToComponent(o.on:K2_GetRootComponent(), 'None', 1, 1, 1, false)   -- 1: stays where it is
  end

  local one = { object = component }
  function one.playing()
    -- The engine would leave it where the object was, for ever.
    if o.on and not one.stopped and not pcall(function() return o.on:K2_GetActorLocation() end) then one.stop() end
    return component:IsActive() or not one.stopped and component.bIsActive
  end
  function one.stop() one.stopped = true component:Deactivate() end
  function one.remove() component:K2_DestroyComponent(component) end
  return one
end

return by
