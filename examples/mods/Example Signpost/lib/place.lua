-- Puts a model where the mouse points, in games made with Unity and with Unreal.
-- `unity-models` and `unreal-models` come with LudoLens, in scripts/lib; every mod can use them.

local place = {}
local unity = pcall(Lens.class, 'UnityEngine.Object')
local models = require(unity and 'unity-models' or 'unreal-models')

-- Returns what take() needs, or nil. `hit` is what Lens.onKey gives.
function place.put(file, hit)
  if unity then
    local like = models.rendererOf(hit)
    if like then return models.make(file, hit.point, 1, 0, like) end
    return print('nothing there has a material that the model could use')
  end
  local p = hit.point
  return models.make(file, { p.X, p.Y, p.Z }, 1, 0, hit.object, models.materialOf(hit.object, hit.component))
end

place.take = models.take
return place
