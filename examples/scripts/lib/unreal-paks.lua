-- local paks = require('unreal-paks'): opens paks made with the Unreal editor, and puts what is in them into the level.
-- paks.open(file) returns true, or nil and the reason; paks.list(file) the assets in it; paks.load(path) one of them.
-- paks.make(path, at, size, turn, near, animation) returns an actor, paks.take(actor) removes it again.
-- paks.spawn(class, near, at, size, turn, prepare) returns a new actor of a class; prepare(actor) runs before it begins.
-- A pak stays open until the game ends: the engine may still be reading from it.

local System = Lens.class('Engine.KismetSystemLibrary')
local Statics = Lens.class('Engine.GameplayStatics')
local paks = {}

-- Looks into the list of files at the end of a pak. Returns the names, or nil and the reason.
local function files(file)
  local f = io.open(file, 'rb')
  if not f then return nil, 'there is no file ' .. file end
  local found, problem
  local ok, message = pcall(function()
    local size = f:seek('end')
    local rest = math.min(size, 300)
    f:seek('set', size - rest)
    local tail, at = f:read(rest), nil
    for i = #tail - 43, 1, -1 do   -- the length of what follows depends on the version
      if tail:sub(i, i + 3) == '\xE1\x12\x6F\x5A' then at = i break end
    end
    if not at then problem = 'this is not a pak' return end
    local version, from, bytes = string.unpack('<I4i8i8', tail, at + 4)
    if version >= 4 and at > 1 and tail:byte(at - 1) == 1 then problem = 'its list of files is encrypted' return end
    local function part(from, bytes) f:seek('set', from) return f:read(bytes) end
    local index, p = part(from, bytes), 1
    local function text()
      local n
      n, p = string.unpack('<i4', index, p)
      local s
      if n >= 0 then s, p = index:sub(p, p + n - 2), p + n
      else   -- two bytes for each letter
        s = {}
        for i = 1, -n - 1 do s[i] = utf8.char((string.unpack('<I2', index, p + (i - 1) * 2))) end
        s, p = table.concat(s), p - 2 * n
      end
      return s
    end
    local function number(format)
      local v
      v, p = string.unpack(format, index, p)
      return v
    end
    local mount, count = text(), number('<i4')
    found = {}
    if version >= 10 then
      p = p + 8
      if number('<i4') ~= 0 then p = p + 36 end
      if number('<i4') == 0 then problem, found = 'it has no list of files', nil return end
      local place, length = number('<i8'), number('<i8')
      index, p = part(place, length), 1
      for _ = 1, number('<i4') do
        local folder = text()
        for _ = 1, number('<i4') do
          found[#found + 1] = mount .. folder:gsub('^/', '') .. text()
          p = p + 4
        end
      end
    else
      for _ = 1, count do
        found[#found + 1] = mount .. text()
        p = p + 24
        local method = version == 8 and #tail - at + 1 == 172 and number('<I1') or number('<I4')   -- 4.22 had one byte here
        p = p + 20 + (version == 1 and 8 or 0)
        if version >= 3 then
          if method ~= 0 then p = p + 16 * number('<i4') end
          p = p + 5
        end
      end
    end
  end)
  f:close()
  if not ok then return nil, 'cannot read its list of files: ' .. message end
  return found, problem
end

-- The paths of the assets in a pak, as paks.load() takes them; nil and the reason if there are none.
function paks.list(file)
  local names, problem = files(file)
  if not names then return nil, problem end
  local list, other = {}, nil
  local known, project = pcall(function() return System.GetGameName() end)
  for _, name in ipairs(names) do
    local where, path = name:match('([^/]+)/Content/(.+)%.uasset$')
    if path and known and project and where ~= 'Engine' and where:lower() ~= project:lower() then other = where
    elseif path and not name:find('/Plugins/') then
      list[#list + 1] = (where == 'Engine' and '/Engine/' or '/Game/') .. path .. '.' .. path:match('[^/]*$')
    end
  end
  table.sort(list)
  if #list > 0 then return list end
  if other then return nil, ("it was made in a project named %s, but this game only looks into %s: name the project so, and package it again"):format(other, project) end
  local beside = io.open((file:gsub('%.pak$', '.utoc')), 'rb')
  if not beside then return nil, 'there are no assets in it' end
  beside:close()
  return nil, 'its assets are in the .utoc and .ucas files beside it, which cannot be listed; give the path yourself'
end

-- Files of a pak with a higher order come before those of others with the same name.
function paks.open(file, order)
  local ok, done = pcall(function() return Lens.class('Core.CoreDelegates').MountPak(file, order or 1000) end)
  if ok and done then return true end
  local why = tostring(done):gsub('^[^:]*:%d+: ', '')
  if ok then
    why = 'the engine refused it'
    for _, kind in ipairs { 'utoc', 'ucas' } do
      local beside = io.open((file:gsub('pak$', kind)), 'rb')
      if beside then beside:close() else why = why .. '; there is no .' .. kind .. ' file beside it, which many games since Unreal 5 need' end
    end
  end
  return nil, ('cannot open %s: %s'):format(file:match('[^/\\]*$'), why)
end

-- '/Game/Folder/Name' or '/Game/Folder/Name.Name'. Of a Blueprint, this is the class made from it.
function paks.load(path)
  if not path:find('%.[^/]*$') then path = path .. '.' .. path:match('[^/]*$') end
  if path:sub(-2) == '_C' then return System.LoadClassAsset_Blocking(path) end
  return System.LoadAsset_Blocking(path) or System.LoadClassAsset_Blocking(path .. '_C')   -- games are without the Blueprint itself
end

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

function paks.spawn(class, near, at, size, turn, prepare)
  local transform = near:GetTransform()   -- of any actor, to get a value of the right kind
  local half = math.rad(turn) / 2
  transform.Translation = { X = at[1], Y = at[2], Z = at[3] }   -- centimetres
  transform.Rotation = { X = 0, Y = 0, Z = math.sin(half), W = math.cos(half) }
  transform.Scale3D = { X = size, Y = size, Z = size }
  local actor = call('BeginDeferredActorSpawnFromClass', near, class, transform, 1, nil)   -- 1: even if something is in the way
  if not actor then error('the game did not spawn the actor', 0) end
  if prepare then prepare(actor) end
  call('FinishSpawningActor', actor, transform)
  return actor
end

-- `path` is a mesh with or without bones, or a Blueprint of an actor. `near` is any actor in the level, `turn` in degrees,
-- `animation` the path of one for the bones; it plays over and over.
function paks.make(path, at, size, turn, near, animation)
  local asset = paks.load(path)
  if not asset then return print('there is no ' .. path .. ', or it was made for another version of the engine') end
  local kind = tostring(Lens.classof(asset))
  if kind:find('StaticMesh') then
    return paks.spawn(Lens.typeof(Lens.class('Engine.StaticMeshActor')), near, at, size, turn, function(actor)
      actor.StaticMeshComponent:SetMobility(2)   -- others cannot get a new mesh
      actor.StaticMeshComponent:SetStaticMesh(asset)
    end)
  elseif kind:find('SkeletalMesh') then
    local actor = paks.spawn(Lens.typeof(Lens.class('Engine.SkeletalMeshActor')), near, at, size, turn, function(actor)
      actor.SkeletalMeshComponent:SetMobility(2)
      local part = actor.SkeletalMeshComponent
      if not pcall(function() part:SetSkinnedAssetAndUpdate(asset, true) end) then   -- its name since Unreal 5.1
        part:SetSkeletalMesh(asset, true)
      end
    end)
    local moves = animation and paks.load(animation)
    if moves then actor.SkeletalMeshComponent:PlayAnimation(moves, true)
    elseif animation then print('there is no animation ' .. animation) end
    return actor
  elseif kind:find('GeneratedClass') then
    return paks.spawn(asset, near, at, size, turn)
  end
  print(('%s is a %s; only meshes and Blueprints of actors can be put into a level'):format(path, kind))
end

function paks.take(actor)
  pcall(function() actor:K2_DestroyActor() end)   -- it may be gone by now
end

return paks
