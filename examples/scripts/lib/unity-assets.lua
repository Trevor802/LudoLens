-- Finds what the game has loaded, by class and name. "Copy path" on the page "Game assets" writes such a line for you.
-- local assets = require('unity-assets')
-- assets.find('UnityEngine.Texture2D', 'Rock')       the asset, or nil if it is not loaded now
-- assets.all('UnityEngine.Texture2D', 'Rock')        a table with all of that name, as names need not be unique
-- Both take what else has to be so:  assets.find('UnityEngine.Texture2D', 'atlas0', { width = 1024, height = 2048 })
--
-- Unity has no paths for what is loaded. It is only there while the game needs it, so ask when you use it and not at the
-- start of the script, which may be before the first level.

local assets = {}

-- Objects of the level may have the name of a prefab. A prefab itself is in no scene, and only the outermost object counts.
local function isPrefab(object)
  local handle = object.scene.m_Handle
  if type(handle) == 'table' then handle = select(2, next(handle)) end -- a structure of its own in Unity 6
  return handle == 0 and not object.transform.parent
end

local function fits(asset, also)
  for member, value in pairs(also or {}) do
    if asset[member] ~= value then return false end
  end
  return true
end

function assets.all(class, name, also)
  local found = {}
  local list = Lens.class('UnityEngine.Resources')['FindObjectsOfTypeAll(Type)'](Lens.typeof(Lens.class(class)))
  for _, asset in pairs(list) do
    if asset.name == name and (class ~= 'UnityEngine.GameObject' or isPrefab(asset)) and fits(asset, also) then found[#found + 1] = asset end
  end
  return found
end

function assets.find(class, name, also) return assets.all(class, name, also)[1] end

return assets
