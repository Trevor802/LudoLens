-- J puts a 3D model where the mouse points, K takes the last one away again. A list puts models into every level.
-- All of them disappear when the script stops.
--
-- Import a GLB, FBX or OBJ file in the Assets list, press "Copy path" there, and paste it below. FBX files become GLB
-- files on the way, with their pictures inside. J tells what to add to the list.
-- The material is made like that of the object under the mouse, as games only have the shaders that they use themselves.
-- Animations play over and over. A character moves its bones, too.

local model = Lens.assets .. '/General/model.glb'   -- for J
local size, turn = 1, 0                             -- how much larger, and how far it is turned, in degrees
local animation = nil                               -- its name or number, as the log tells; nil: the first one; false: none
local body = 'still'                                -- 'still': one can stand on it; 'loose': it falls and can be pushed; 'none': everything passes through
local weight, friction, bounce = nil, nil, nil   -- kilograms; 0 like ice, 1 like rubber; 0 to 1. nil: as the game has it
local always = {                                    -- `like`: the object whose material it gets; nothing happens where there is none
                                                    -- `layer`: which things it collides with, as J tells; may be left out
  -- { model = Lens.assets .. '/General/model.glb', at = { 0, 0, 0 }, size = 1, turn = 0, like = 'Wall', animation = 'Walk', body = 'loose', weight = 20, friction = 0.8, bounce = 0.3, layer = 0 },
}
local property = nil                                -- which texture of the material, such as '_MainTex'; nil: guess
local likeName = nil                                -- for J: the object whose material to use; nil: the one under the mouse
local putKey, backKey = 'J', 'K'

local models = require('unity-models')
local put = {}    -- what J made: lists of objects
local kept = {}   -- what the list made

local function putAlways()
  while #kept > 0 do models.take(table.remove(kept)) end
  if #always == 0 then return end
  local byName = {}
  for _, renderer in ipairs(Lens.instances(Lens.class('UnityEngine.Renderer'))) do
    if models.isMesh(renderer) then byName[renderer.gameObject.name] = renderer end
  end
  for _, m in ipairs(always) do
    local like = byName[m.like]
    if like then kept[#kept + 1] = models.make(m.model, m.at, m.size or 1, m.turn or 0, like, property, m.animation, { m.body, weight = m.weight, friction = m.friction, bounce = m.bounce }, m.layer) end
  end
end

function onEnable()
  putAlways()
  -- Unity calls this when a scene has been loaded and its objects are there.
  Lens.hook(Lens.class('UnityEngine.SceneManagement.SceneManager'), 'Internal_SceneLoaded', { leave = putAlways })

  Lens.onKey(putKey, function(hit)
    if not hit then return print('nothing solid there') end
    local like
    if likeName then like = models.rendererNamed(likeName) else like = models.rendererOf(hit) end
    if not like then return print((likeName or tostring(hit.object)) .. ' has no material to use; point at something else, or change likeName') end
    local below, ground = models.groundOf(hit, 3)
    local p = { x = hit.point.x, y = hit.point.y, z = below.z }
    local made = models.make(model, p, size, turn, like, property, animation, { body, weight = weight, friction = friction, bounce = bounce }, ground)
    if not made then return end
    put[#put + 1] = made
    local feel = (weight and ', weight = ' .. weight or '') .. (friction and ', friction = ' .. friction or '') .. (bounce and ', bounce = ' .. bounce or '')
    local name = model:sub(1, #Lens.assets) == Lens.assets and ("Lens.assets .. '%s'"):format(model:sub(#Lens.assets + 1)) or ("'%s'"):format(model)
    print(("For every level, add to the list: { model = %s, at = { %.2f, %.2f, %.2f }, size = %s, turn = %s, like = '%s'%s%s },")
      :format(name, p.x, p.y, p.z, size, turn, like.gameObject.name, animation ~= nil and (type(animation) == 'string' and ", animation = '%s'" or ', animation = %s'):format(animation) or '',
        (body ~= 'still' and (", body = '%s'"):format(body) or '') .. feel .. (made.layer and (', layer = %d'):format(made.layer) or '')))
  end)
  Lens.onKey(backKey, function()
    if #put > 0 then models.take(table.remove(put)) end
  end)
end

function onDisable()
  while #put > 0 do models.take(table.remove(put)) end
  while #kept > 0 do models.take(table.remove(kept)) end
end
