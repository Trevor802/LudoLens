-- local bundles = require('unity-bundles'): opens AssetBundles, which the Unity editor makes, and puts what is inside into the scene.
-- local bundle, problem = bundles.open(file)      opens a file, or gives the one that is open already; nil and a text if it cannot
-- bundle:names()                                  the names of the objects inside that can be put into the scene
-- bundle:describe()                               the same as a text
-- bundle:load(name, class)                        an asset by its name; nil: the first object. `class`: 'UnityEngine.Texture2D' and so on;
--                                                 nil: 'UnityEngine.GameObject'
-- bundle:make(name, at, size, turn, like)         puts an object into the scene and returns a list for take(). `turn` in degrees.
--                                                 `like` is a renderer of the game, whose material stands in for those that the
--                                                 game cannot show; with `all`, a sixth argument, for every one of them; may be nil
-- bundles.take(made)                              removes it again
-- bundles.close()                                 closes all files; whatever came from them disappears. Call it in onDisable

local Object = Lens.class('UnityEngine.Object')
local textures = require('unity-textures')
local bundles, opened, Bundle = {}, {}, {}
Bundle.__index = Bundle

local function try(f, ...)
  local ok, result = pcall(f, ...)
  if ok then return result end
end

-- The version of Unity that made the file, or nil and what is wrong with it.
local function madeWith(file)
  local f = io.open(file, 'rb')
  if not f then return nil, 'there is no file ' .. file end
  local start = f:read(128) or ''
  f:close()
  if start:sub(1, 5) ~= 'Unity' then return nil, file:match('[^/]*$') .. ' is not an AssetBundle' end
  local kind, at = string.unpack('z', start)
  if kind ~= 'UnityFS' then return nil, file:match('[^/]*$') .. ' was made with a version of Unity that is too old' end
  local _, _, version = string.unpack('>I4zz', start .. '\0\0', at)   -- the format, the oldest player, the editor
  return version
end

local function gameVersion()
  return try(function() return Lens.class('UnityEngine.Application').unityVersion end) or 'an unknown version'
end

-- Games leave out what they do not use themselves. Many have only the functions that load in the background, but asking for
-- the result right away makes Unity finish at once.
local function either(now, later, result)
  local ok, value = pcall(now)
  if ok then return value end
  local missing = tostring(value):find('has no member', 1, true)
  if not missing then error(value, 0) end
  return later()[result]
end

function bundles.open(file)
  if opened[file] then return opened[file] end
  local version, problem = madeWith(file)
  if not version then return nil, problem end
  local found, AssetBundle = pcall(Lens.class, 'UnityEngine.AssetBundle')
  if not found then return nil, 'this game was built without AssetBundles; use a GLB file and import-model.lua' end
  local ok, handle = pcall(either, function() return AssetBundle['LoadFromFile(String)'](file) end,
    function() return AssetBundle['LoadFromFileAsync(String)'](file) end, 'assetBundle')
  if not ok then return nil, 'this game cannot open AssetBundles: ' .. tostring(handle) end
  if not handle then
    return nil, ('Unity cannot open %s. It was made with Unity %s, and the game has %s; make it for Windows, with the same version or an older one. Or it is open already.')
      :format(file:match('[^/]*$'), version, gameVersion())
  end
  if try(function() return handle.isStreamedSceneAssetBundle end) then
    handle['Unload(Boolean)'](handle, true)
    return nil, file:match('[^/]*$') .. ' has whole scenes inside; make one of prefabs'
  end
  local bundle = setmetatable({ handle = handle, file = file }, Bundle)
  opened[file] = bundle
  return bundle
end

function bundles.close()
  for _, bundle in pairs(opened) do pcall(function() bundle.handle['Unload(Boolean)'](bundle.handle, true) end) end
  opened = {}
end

function bundles.take(made)
  for i = #made, 1, -1 do pcall(function() Object['Destroy(Object)'](made[i]) end) end   -- it may be gone by now
end

-- Every asset of a class. This loads them all.
local function everything(handle, type)
  return either(function() return handle['LoadAllAssets(Type)'](handle, type) end, function() return handle['LoadAllAssetsAsync(Type)'](handle, type) end, 'allAssets') or {}
end

function Bundle:names()
  if self.list then return self.list end
  local list, handle = {}, self.handle
  local paths = try(function() return handle:GetAllAssetNames() end)
  self.paths = {}
  if paths then
    for _, path in pairs(paths) do   -- 'assets/things/totem.prefab'
      local name, kind = path:match('([^/]*)%.(%w+)$')
      kind = kind and kind:lower()
      if kind and (' prefab fbx obj blend dae '):find(' ' .. kind .. ' ', 1, true) then
        if not self.paths[name] then list[#list + 1] = name end
        if not self.paths[name] or kind == 'prefab' then self.paths[name] = path end
      end
    end
  else   -- they have to be loaded to learn what they are called
    local seen = {}
    for _, object in pairs(everything(handle, Lens.typeof(Lens.class('UnityEngine.GameObject')))) do
      local name = object.name
      if not seen[name] then seen[name], list[#list + 1] = true, name end
    end
  end
  table.sort(list)
  self.list = list
  return list
end

function Bundle:load(name, class)
  name = name or self:names()[1]
  if not name then return nil end
  self:names()
  local handle, type = self.handle, Lens.typeof(Lens.class(class or 'UnityEngine.GameObject'))
  local path = not class and self.paths[name] or name
  local asset = either(function() return handle['LoadAsset(String,Type)'](handle, path, type) end, function() return handle['LoadAssetAsync(String,Type)'](handle, path, type) end, 'asset')
  if asset then return asset end
  for _, other in pairs(everything(handle, type)) do   -- not every bundle can be asked for a name without its folder
    if other.name == name then return other end
  end
  return nil
end

local function listed(names)
  local more = #names - 20
  return table.concat(names, ', ', 1, math.min(#names, 20)) .. (more > 0 and (' and %d more'):format(more) or '')
end

function Bundle:describe()
  return #self:names() > 0 and listed(self:names()) or 'none'
end

-- Whether the game has a render pipeline of its own (URP, HDRP or another), not the one built into Unity.
local function hasPipeline()
  local Settings = try(Lens.class, 'UnityEngine.Rendering.GraphicsSettings')
  for _, name in ipairs { 'currentRenderPipeline', 'renderPipelineAsset', 'defaultRenderPipeline' } do
    if Settings and try(function() return Settings[name] end) then return true end
  end
  return false
end

-- Pink things have the shader that Unity takes when the right one is missing or does not fit. Those with a shader for light of
-- the built-in pipeline are not seen at all in a game with another one, though Unity calls the shader supported.
local function isBroken(material, pipeline)
  local shader = material.shader
  if not shader then return true end
  local name = shader.name
  if name == 'Hidden/InternalErrorShader' or try(function() return shader.isSupported end) == false then return true end
  return pipeline and (name:find('^Standard') or name:find('^Legacy Shaders/') or name:find('^Mobile/') or name:find('^Nature/')) ~= nil
end

-- A copy of the game's material with the picture of the one from the bundle.
local function replace(material, like, made)
  local copy = Object['Instantiate(Object)'](like)
  made[#made + 1] = copy
  local property, all = textures(copy)
  local picture
  local name = textures(material)
  if name then picture = material['GetTexture(String)'](material, name) end
  if not picture and property then   -- it still knows its pictures, but tells only those that its shader has
    local probe = Object['Instantiate(Object)'](material)
    made[#made + 1] = probe
    pcall(function()
      probe.shader = like.shader
      picture = probe['GetTexture(String)'](probe, property)
    end)
  end
  if property then
    copy['SetTexture(String,Texture)'](copy, property, picture)
    for _, other in ipairs(all) do   -- the bumps of the other object do not fit
      local lower = other:lower()
      if other ~= property and (lower:find('normal') or lower:find('bump')) then try(function() copy['SetTexture(String,Texture)'](copy, other, nil) end) end
    end
  end
  return copy, picture ~= nil
end

local function repair(object, renderer, all, made)
  local like = renderer and renderer.sharedMaterial
  local done, broken, plain, pipeline = {}, 0, 0, hasPipeline()
  local type = Lens.typeof(Lens.class('UnityEngine.Renderer'))
  for _, part in pairs(object['GetComponentsInChildren(Type,Boolean)'](object, type, true)) do
    if renderer then   -- 2D games draw in layers, and a black one may cover everything below
      try(function() part.sortingLayerID, part.sortingOrder = renderer.sortingLayerID, renderer.sortingOrder end)
    end
    local materials, changed, gaps = {}, false, false
    for i, material in pairs(part.sharedMaterials) do
      materials[i + 1] = material
      if material and (all or isBroken(material, pipeline)) then
        local key = tostring(try(function() return material:GetInstanceID() end) or material.name)
        if not done[key] then
          broken = broken + 1
          if like then
            local copy, picture = replace(material, like, made)
            done[key] = copy
            if not picture then plain = plain + 1 end
          end
        end
        if done[key] then materials[i + 1], changed = done[key], true end
      elseif not material then gaps = true end   -- a list cannot have them
    end
    if changed and not gaps then part.sharedMaterials = materials end
  end
  return broken, plain
end

function Bundle:make(name, at, size, turn, like, all)
  local prefab = self:load(name)
  if not prefab then return print(('%s has no object%s; those in it: %s'):format(self.file:match('[^/]*$'), name and ' ' .. name or '', self:describe())) end
  local half = math.rad(turn or 0) / 2
  local made = {}
  local ok, why = pcall(function()
    local object = Object['Instantiate(Object)'](prefab)
    made[1] = object
    local transform = object.transform
    local s = transform.localScale
    transform.position = at
    local r, y, w = transform.rotation, math.sin(half), math.cos(half)   -- turned on top of how the prefab stands
    transform.rotation = { w * r.x + y * r.z, w * r.y + y * r.w, w * r.z - y * r.x, w * r.w - y * r.y }
    transform.localScale = { s.x * size, s.y * size, s.z * size }
    object:SetActive(true)
    local broken, plain = repair(object, like, all, made)
    if broken > 0 and not like then print(broken .. ' of its materials do not work in this game; point at an object whose material to use')
    elseif broken > 0 then print(('%d of its materials use that of %s%s'):format(broken, like.gameObject.name, plain > 0 and '; ' .. plain .. ' without a picture' or '')) end
  end)
  if ok then return made end
  bundles.take(made)
  print('this game cannot make it: ' .. tostring(why))
end

return bundles
