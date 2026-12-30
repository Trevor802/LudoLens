-- T puts a picture on the object under the mouse, Y takes the last one off again. A list puts them on in every level.
-- All of them come off when the script stops.
--
-- Import a PNG or JPG file in the Assets list, press "Copy path" there, and paste it below. T tells what to add to the list.
-- The picture replaces one texture of the object's material, so light and shadow stay as they were. How it lies on the
-- object depends on how the original one does. Parts that share a mesh component change together. Terrain stays as it is.

local picture = Lens.assets .. '/General/picture.png'   -- for T
local always = {                                        -- replaced whenever a level is loaded: the name of the object and the picture
  -- ['Wall_12'] = Lens.assets .. '/General/wall.png',
}
local parameter = nil              -- which texture of the material, such as 'Diffuse'; the log lists them. nil: guess
local putKey, backKey = 'T', 'Y'

local Rendering = Lens.class('Engine.KismetRenderingLibrary')
local System = Lens.class('Engine.KismetSystemLibrary')
local colourTexture = require('unreal-textures')
local watchLevels = require('unreal-levels')
local changes = {}   -- how to undo each key press
local kept = {}      -- how to undo what the list did
local quiet = false  -- while the list is gone through, which may replace a lot

local function detail(text)
  if not quiet then print(text) end
end

-- Replaces a texture in one material of a component. Returns a function that undoes it, or nil if there is no such texture.
local function put(component, slot, texture)
  local old = component:GetMaterial(slot)
  if not old then return end
  -- Materials cannot be changed while the game runs, but dynamic instances of them can. This makes one, unless the
  -- game has done so already.
  local material = component:CreateDynamicMaterialInstance(slot, nil, 'None')
  if not material then return end
  local guess, found = colourTexture(material)
  local name = parameter or guess
  local before = name and material:K2_GetTextureParameterValue(name)
  if not before then
    component:SetMaterial(slot, old)
    print(string.format('%s: nothing to replace. Its textures: %s', tostring(old), table.concat(found, ', ')))
    return
  end
  material:SetTextureParameterValue(name, texture)
  detail(string.format('%s: replaced %s. Its textures: %s', tostring(old), name, table.concat(found, ', ')))
  if material == old then return function() material:SetTextureParameterValue(name, before) end end
  return function() component:SetMaterial(slot, old) end
end

-- For objects whose textures are fixed. The engine has a material for 3D widgets that shows any picture, but without light.
local function putPlain(component, slot, texture)
  local path = '/Engine/EngineMaterials/Widget3DPassThrough_Opaque.Widget3DPassThrough_Opaque'
  local plain = System.LoadAsset_Blocking(path)
  if not plain then return print('the game does not have ' .. path) end
  local old = component:GetMaterial(slot)
  component:CreateDynamicMaterialInstance(slot, plain, 'None'):SetTextureParameterValue('SlateUI', texture)
  detail(tostring(old) .. ': replaced as a whole')
  return function() component:SetMaterial(slot, old) end
end

-- What is hit is often a simple shape around the visible one, for example that of a character.
local function visibleParts(actor, component)
  if component and component:GetNumMaterials() > 0 then return { component } end
  local parts = {}
  if component and tostring(Lens.classof(component)):find('Landscape') then return parts end   -- it would be the grass on it
  for _, c in pairs(actor:K2_GetComponentsByClass(Lens.typeof(Lens.class('Engine.MeshComponent')))) do
    if c:IsVisible() then parts[#parts + 1] = c end
  end
  return parts
end

local function undo(change)
  for i = #change, 1, -1 do pcall(change[i]) end   -- the object may be gone by now
end

-- Puts a picture on an actor, or only on one component of it. Returns how to undo it, or nil if nothing was replaced.
local function putOn(actor, component, file)
  -- Each time anew: the engine throws away what no object uses, such as when a level ends.
  local texture = Rendering.ImportFileAsTexture2D(actor, file)
  if not texture then return print('there is no file ' .. file .. ', or the engine cannot read it') end
  local change = {}
  local parts = visibleParts(actor, component)
  for _, way in ipairs(parameter and { put } or { put, putPlain }) do
    if #change == 0 then
      for _, c in ipairs(parts) do
        for slot = 0, c:GetNumMaterials() - 1 do change[#change + 1] = way(c, slot, texture) end
      end
    end
  end
  if #change > 0 then return change end
  print('nothing replaced on ' .. tostring(actor))
end

-- Goes through the list. Levels may also be loaded one after the other, so everything comes off first.
local function putAlways()
  while #kept > 0 do undo(table.remove(kept)) end
  quiet = true
  for _, actor in ipairs(Lens.instances(Lens.class('Engine.Actor'))) do
    local ok, name = pcall(System.GetObjectName, actor)   -- the game may just be removing it
    local change = ok and always[name] and putOn(actor, nil, always[name])
    if change then
      kept[#kept + 1] = change
      print(name .. ': replaced')
    end
  end
  quiet = false
end

function onEnable()
  if next(always) then watchLevels(putAlways) end
  Lens.onKey(putKey, function(hit)
    if not hit then return print('nothing solid there') end
    local change = putOn(hit.object, hit.component, picture)
    if not change then return end
    changes[#changes + 1] = change
    local name = picture:sub(1, #Lens.assets) == Lens.assets and ("Lens.assets .. '%s'"):format(picture:sub(#Lens.assets + 1)) or ("'%s'"):format(picture)
    print(("For every level, add to the list: ['%s'] = %s,"):format(System.GetObjectName(hit.object), name))
  end)
  Lens.onKey(backKey, function()
    local change = table.remove(changes)
    if change then undo(change) end
  end)
end

function onDisable()
  while #changes > 0 do undo(table.remove(changes)) end
  while #kept > 0 do undo(table.remove(kept)) end
end
