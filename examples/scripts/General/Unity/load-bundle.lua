-- N puts an object from an AssetBundle where the mouse points, M takes the last one away again. A list puts objects into every level.
-- All of them disappear when the script stops.
--
-- An AssetBundle is made with the Unity editor and keeps everything that a prefab has: materials, shaders, animations,
-- particles, lights, sounds and shapes for collisions. Scripts work only if the game has them. The editor must not be
-- newer than the game's version of Unity, which the log tells if a file cannot be opened. How to make one: docs/scripting.md.
--
-- Import the file in the Assets list, press "Copy path" there, and paste it below. N tells what to add to the list.

local bundle = Lens.assets .. '/General/model.bundle'   -- for N
local object = nil                                      -- which object in it, as the log tells; nil: the first one
local size, turn = 1, 0                                 -- how much larger, and how far it is turned, in degrees
local needs = {}                                        -- other bundles that these use, such as one with shared materials
local always = {                                        -- `like`: only where there is an object of this name; nil: in every scene
  -- { bundle = Lens.assets .. '/General/model.bundle', object = 'House', at = { 0, 0, 0 }, size = 1, turn = 0, like = 'Wall' },
}
local borrow = false                                    -- true: use the material of the object under the mouse for everything, not only for what the game cannot show
local putKey, backKey = 'N', 'M'

local bundles, models = require('unity-bundles'), require('unity-models')
local put = {}    -- what N made: lists of objects
local kept = {}   -- what the list made

local function make(file, name, at, s, t, like)
  for _, other in ipairs(needs) do
    local ok, problem = bundles.open(other)
    if not ok then print(problem) end
  end
  local opened, problem = bundles.open(file)
  if not opened then return print(problem) end
  return opened:make(name, at, s or 1, t or 0, like, borrow), opened
end

local function putAlways()
  while #kept > 0 do bundles.take(table.remove(kept)) end
  for _, b in ipairs(always) do
    local like = b.like and models.rendererNamed(b.like)
    if like or not b.like then kept[#kept + 1] = make(b.bundle, b.object, b.at, b.size, b.turn, like) end
  end
end

function onEnable()
  putAlways()
  -- Unity calls this when a scene has been loaded and its objects are there.
  Lens.hook(Lens.class('UnityEngine.SceneManagement.SceneManager'), 'Internal_SceneLoaded', { leave = putAlways })

  Lens.onKey(putKey, function(hit)
    if not hit then return print('nothing solid there') end
    local like = models.rendererOf(hit)
    local made, opened = make(bundle, object, hit.point, size, turn, like)
    if not made then return end
    put[#put + 1] = made
    local name = object or opened:names()[1]
    print('objects in it: ' .. opened:describe())
    local path = bundle:sub(1, #Lens.assets) == Lens.assets and ("Lens.assets .. '%s'"):format(bundle:sub(#Lens.assets + 1)) or ("'%s'"):format(bundle)
    print(("For every level, add to the list: { bundle = %s, object = '%s', at = { %.2f, %.2f, %.2f }, size = %s, turn = %s%s },")
      :format(path, name, hit.point.x, hit.point.y, hit.point.z, size, turn, like and (", like = '%s'"):format(like.gameObject.name) or ''))
  end)
  Lens.onKey(backKey, function()
    if #put > 0 then bundles.take(table.remove(put)) end
  end)
end

function onDisable()
  while #put > 0 do bundles.take(table.remove(put)) end
  while #kept > 0 do bundles.take(table.remove(kept)) end
  bundles.close()
end
