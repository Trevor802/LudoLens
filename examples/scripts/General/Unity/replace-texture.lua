-- T puts a picture on the object under the mouse, Y takes the last one off again. A list puts them on in every level.
-- All of them come off when the script stops.
--
-- Import a PNG or JPG file in the Assets list, press "Copy path" there, and paste it below. T tells what to add to the list.
-- The picture replaces one texture of the object's material, so light and shadow stay as they were. How it lies on the
-- object depends on how the original one does. Sprites (2D) are replaced as a whole. Animated 2D objects may put
-- their own back at once.

local picture = Lens.assets .. '/General/picture.png'   -- for T
local always = {                                        -- replaced whenever a level is loaded: the name of the object and the picture
  -- ['Wall'] = Lens.assets .. '/General/wall.png',
}
local property = nil               -- which texture of the material, such as '_MainTex'; the log lists them. nil: guess
local target = nil                 -- the name of the object, if the log says that the script cannot tell; nil: under the mouse
local putKey, backKey = 'T', 'Y'

local Object = Lens.class('UnityEngine.Object')
local Texture2D = Lens.class('UnityEngine.Texture2D')
local Renderer = Lens.class('UnityEngine.Renderer')
local textures = require('unity-textures')
local changes = {}   -- how to undo each key press
local kept = {}      -- how to undo what the list did
local quiet = false  -- while the list is gone through, which may replace a lot

local function detail(text)
  if not quiet then print(text) end
end

-- Games leave out what they do not use themselves, so a few things below are tried in more than one way.
local function try(f, ...)
  local ok, result = pcall(f, ...)
  if ok then return result end
end

local function load(file)
  local bytes = try(function() return Lens.class('System.IO.File').ReadAllBytes(file) end)
  if not bytes then return print('there is no file ' .. file) end
  local texture = Texture2D(2, 2)   -- takes the size of the picture
  local ImageConversion = Lens.class('UnityEngine.ImageConversion')
  if ImageConversion.LoadImage(texture, bytes) then return texture end
  Object['Destroy(Object)'](texture)
  print('Unity cannot read ' .. file)
end

-- Returns a copy of the material with the picture in it, or nil.
local function changed(material, texture)
  if not material then return end
  local guess, names = textures(material)
  local name = property or guess
  local list = table.concat(names, ', ')
  if not name or not material['HasProperty(String)'](material, name) then
    return print(string.format('%s: nothing to replace. Its textures: %s', tostring(material), list))
  end
  local copy = Object['Instantiate(Object)'](material)   -- other objects may use the same one
  copy['SetTexture(String,Texture)'](copy, name, texture)
  detail(string.format('%s: replaced %s. Its textures: %s', tostring(material), name, list))
  return copy
end

-- These return a function that undoes the change, or nil.
local function putSprite(renderer, texture)
  local old = renderer.sprite
  if not old then return end
  local size, w, h = old.bounds.m_Extents, texture.width, texture.height
  local perUnit = math.max(w / (size.x * 2), h / (size.y * 2))   -- pixels; so that it fits into the old one
  local middle = try(function() return { old.pivot.x / old.rect.m_Width, old.pivot.y / old.rect.m_Height } end) or { 0.5, 0.5 }
  local new = Lens.class('UnityEngine.Sprite').Create(texture, { 0, 0, w, h }, middle, perUnit)
  renderer.sprite = new
  detail(tostring(old) .. ': replaced')
  return function()
    renderer.sprite = old
    Object['Destroy(Object)'](new)
  end
end

local function putMaterials(renderer, texture)
  -- `sharedMaterials` is all of them, `sharedMaterial` only the first.
  local all = try(function() return renderer.sharedMaterials end)
  local copies = {}
  if all then
    local now = renderer.sharedMaterials   -- another array with the same materials
    for i = 0, #all - 1 do
      local copy = changed(all[i], texture)
      if copy then now[i] = copy; copies[#copies + 1] = copy end
    end
    if #copies > 0 then renderer.sharedMaterials = now end
  end
  local first = not all and renderer.sharedMaterial
  if first then
    copies[1] = changed(first, texture)
    if copies[1] then renderer.sharedMaterial = copies[1] end
  end
  if #copies == 0 then return end
  return function()
    if all then renderer.sharedMaterials = all else renderer.sharedMaterial = first end
    for _, copy in ipairs(copies) do Object['Destroy(Object)'](copy) end
  end
end

-- Whether there is something to replace. Some renderers only are there for the shape or draw a plain colour.
local function hasTexture(renderer)
  if tostring(Lens.classof(renderer)):find('SpriteRenderer') then return renderer.sprite ~= nil end
  local materials = try(function() return renderer.sharedMaterials end) or { [0] = renderer.sharedMaterial }
  for _, material in pairs(materials) do
    if textures(material) then return true end
  end
end

-- The renderers that show something, and no particles.
local function visible()
  local list = {}
  for _, renderer in ipairs(Lens.instances(Renderer)) do
    local kind = tostring(Lens.classof(renderer))
    if kind:find('MeshRenderer') or kind:find('SpriteRenderer') then list[#list + 1] = renderer end
  end
  return list
end

-- What is hit has the shape for collisions. What one sees may be on the same object or below it, or else above it.
local function visibleParts(hit)
  local here, p = hit and hit.object.transform, hit and hit.point
  local below, above, near, seen = {}, {}, {}, {}
  for _, renderer in ipairs(visible()) do
    if renderer.enabled and hasTexture(renderer) then
      local there, name = renderer.transform, renderer.gameObject.name
      if target then
        if name == target then below[#below + 1] = renderer end
      elseif there:IsChildOf(here) then below[#below + 1] = renderer
      elseif here:IsChildOf(there) then above[#above + 1] = renderer
      elseif not seen[name] then
        local bounds = try(function() return renderer.bounds end)
        if bounds then
          local c, e = bounds.m_Center, bounds.m_Extents
          if math.abs(p.x - c.x) <= e.x and math.abs(p.y - c.y) <= e.y and math.abs(p.z - c.z) <= e.z then
            seen[name] = true
            near[#near + 1] = name
          end
        end
      end
    end
  end
  if #below > 0 then return below end
  if #above > 0 then return above end
  if target then return print('nothing visible is named ' .. target) end
  print(tostring(hit.object) .. ' has no texture. What one sees may be separate; set `target` to one of these: ' .. table.concat(near, ', '))
end

local function undo(change)
  for i = #change, 1, -1 do pcall(change[i]) end   -- the object may be gone by now
end

-- Puts a picture on all of these. Returns how to undo it, or nil if nothing was replaced.
local function put(renderers, file)
  local texture = load(file)   -- each time anew: the engine throws away what no object uses, such as when a level ends
  if not texture then return end
  local change = { function() Object['Destroy(Object)'](texture) end }
  for _, renderer in ipairs(renderers) do
    local sprite = tostring(Lens.classof(renderer)):find('SpriteRenderer')
    change[#change + 1] = (sprite and putSprite or putMaterials)(renderer, texture)
  end
  if #change > 1 then return change end
  undo(change)
end

-- Goes through the list. Some objects stay from one level to the next, so everything comes off first.
local function putAlways()
  while #kept > 0 do undo(table.remove(kept)) end
  if not next(always) then return end
  local found = {}
  for _, renderer in ipairs(visible()) do
    local name = renderer.gameObject.name
    if always[name] then
      found[name] = found[name] or {}
      table.insert(found[name], renderer)
    end
  end
  quiet = true
  for name, renderers in pairs(found) do
    local change = put(renderers, always[name])
    if change then
      kept[#kept + 1] = change
      print(('%s: replaced on %d'):format(name, #change - 1))
    end
  end
  quiet = false
end

function onEnable()
  putAlways()
  -- Unity calls this when a scene has been loaded and its objects are there.
  Lens.hook(Lens.class('UnityEngine.SceneManagement.SceneManager'), 'Internal_SceneLoaded', { leave = putAlways })

  Lens.onKey(putKey, function(hit)
    if not hit and not target then return print('nothing solid there') end
    local parts = visibleParts(hit)
    local change = parts and put(parts, picture)
    if not change then return end
    changes[#changes + 1] = change
    local name = picture:sub(1, #Lens.assets) == Lens.assets and ("Lens.assets .. '%s'"):format(picture:sub(#Lens.assets + 1)) or ("'%s'"):format(picture)
    print(("For every level, add to the list: ['%s'] = %s,"):format(parts[1].gameObject.name, name))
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
