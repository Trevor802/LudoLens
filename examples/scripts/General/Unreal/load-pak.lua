-- N puts something from a pak where the mouse points, M takes the last one away again. A list puts things into every level.
-- All of them disappear when the script stops.
--
-- A pak is made with the Unreal editor and keeps everything: materials, bones, animations, particles, sounds, Blueprints.
-- The editor must have the same version as the game, such as 4.27, which the panel shows. How to make one: docs/scripting.md.
--
-- Import the file in the Assets list, press "Copy path" there, and paste it below. If there are .utoc and .ucas files with
-- the same name, import them along with it. The log tells which assets are in it, and N what to add to the list.

local pak = Lens.assets .. '/General/model.pak'
local asset = nil                                       -- a mesh or the Blueprint of an actor; nil: the first mesh in it
local animation = nil                                   -- for a mesh with bones, such as '/Game/MyMod/Walk'
local size, turn = 1, 0                                 -- how much larger, and how far it is turned, in degrees
local always = {                                        -- `like`: only where there is an actor of this name; nil: in every level
  -- { asset = '/Game/MyMod/Robot', at = { 0, 0, 0 }, size = 1, turn = 0, like = 'Wall_12', animation = '/Game/MyMod/Walk' },
}
local putKey, backKey = 'N', 'M'

local System = Lens.class('Engine.KismetSystemLibrary')
local paks, watchLevels, actorsByName = require('unreal-paks'), require('unreal-levels'), require('unreal-actors')
local put = {}    -- the actors that N made
local kept = {}   -- those of the list

local function firstMesh()
  for _, path in ipairs(paks.list(pak) or {}) do
    local found = paks.load(path)
    if found and tostring(Lens.classof(found)):find('Mesh$') then return path end
  end
end

local function putAlways()
  while #kept > 0 do paks.take(table.remove(kept)) end
  local byName, any = actorsByName(), nil
  for _, player in ipairs(Lens.instances(Lens.class('Engine.PlayerController'))) do   -- surely in the level that is played, unlike some others
    if pcall(System.GetObjectName, player) then any = player break end
  end
  for _, a in ipairs(always) do
    local near = any
    if a.like then near = byName[a.like] end
    if near then kept[#kept + 1] = paks.make(a.asset, a.at, a.size or 1, a.turn or 0, near, a.animation) end
  end
end

function onEnable()
  local ok, problem = paks.open(pak)
  if not ok then return print(problem) end
  local list, why = paks.list(pak)
  print(list and 'assets in it:\n  ' .. table.concat(list, '\n  ', 1, math.min(#list, 50)) .. (#list > 50 and '\n  ...' or '') or why)
  if #always > 0 then watchLevels(putAlways) end

  Lens.onKey(putKey, function(hit)
    if not hit then return print('nothing solid there') end
    asset = asset or firstMesh()
    if not asset then return print('there is no mesh in it; write the path of something else at the top of the script') end
    local p = hit.point
    local actor = paks.make(asset, { p.X, p.Y, p.Z }, size, turn, hit.object, animation)
    if not actor then return end
    put[#put + 1] = actor
    print(("For every level, add to the list: { asset = '%s', at = { %.0f, %.0f, %.0f }, size = %s, turn = %s, like = '%s'%s },")
      :format(asset, p.X, p.Y, p.Z, size, turn, System.GetObjectName(hit.object), animation and (", animation = '%s'"):format(animation) or ''))
  end)
  Lens.onKey(backKey, function()
    if #put > 0 then paks.take(table.remove(put)) end
  end)
end

function onDisable()
  while #put > 0 do paks.take(table.remove(put)) end
  while #kept > 0 do paks.take(table.remove(kept)) end
end
