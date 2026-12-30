-- J puts a 3D model where the mouse points, K takes the last one away again. A list puts models into every level.
-- All of them disappear when the script stops.
--
-- Import a GLB, FBX or OBJ file in the Assets list, press "Copy path" there, and paste it below. FBX files become GLB
-- files on the way, with their pictures inside. J tells what to add to the list.
-- The material is made like that of the object under the mouse, as games only have the materials that they use themselves.
-- Animations play over and over: doors, wheels and, in games made with Unreal 4.26, 4.27, 5.3 and 5.4, characters with their own bones.
-- In other games, characters stand still.

local model = Lens.assets .. '/General/model.glb'   -- for J
local size, turn = 1, 0                             -- how much larger, and how far it is turned, in degrees. 1 in the file is a metre
local animation = nil                               -- its name or number, as the log tells; nil: the first one; false: none
local body = 'still'                                -- 'still': one can stand on it; 'loose': it falls and can be pushed; 'none': everything passes through
local weight, friction, bounce = nil, nil, nil   -- kilograms; 0 like ice, 1 like rubber; 0 to 1. nil: as the engine has it
local glow = 1                                      -- how much brighter lamps, eyes and so on of a character shine; try 30 in sunlight
local always = {                                    -- `like`: the object whose material it gets; nothing happens where there is none
  -- { model = Lens.assets .. '/General/model.glb', at = { 0, 0, 0 }, size = 1, turn = 0, like = 'Wall_12', animation = 'Walk', glow = 1, body = 'loose', weight = 20, friction = 0.8, bounce = 0.3 },
}
local parameter = nil                               -- which texture of the material, such as 'Diffuse'; nil: guess
local likeName = nil                                -- for J: the object whose material to use; nil: the one under the mouse
local putKey, backKey = 'J', 'K'

local System = Lens.class('Engine.KismetSystemLibrary')
local models = require('unreal-models')
local watchLevels, actorsByName = require('unreal-levels'), require('unreal-actors')
local put = {}    -- the actors that J made
local kept = {}   -- those of the list

-- The engine's own material for GLB models has this number. A level in sunlight makes all other lights look weak.
local function shine(actor, strength)
  if not actor or strength == 1 then return end
  pcall(function()   -- only characters have this component
    local component = actor.SkeletalMeshComponent
    for slot = 0, component:GetNumMaterials() - 1 do component:GetMaterial(slot):SetScalarParameterValue('EmissiveStrength', strength) end
  end)
end

local function putAlways()
  while #kept > 0 do models.take(table.remove(kept)) end
  local byName = actorsByName()
  for _, m in ipairs(always) do
    local near = byName[m.like]
    if near then
      local actor = models.make(m.model, m.at, m.size or 1, m.turn or 0, near, models.materialOf(near), parameter, m.animation, { m.body, weight = m.weight, friction = m.friction, bounce = m.bounce })
      shine(actor, m.glow or 1)
      kept[#kept + 1] = actor
    end
  end
end

function onEnable()
  if #always > 0 then watchLevels(putAlways) end
  Lens.onKey(putKey, function(hit)
    if not hit then return print('nothing solid there') end
    local p = hit.point
    local near, component = hit.object, hit.component
    if likeName then near, component = models.actorNamed(likeName), nil end
    if not near then return print('there is no ' .. likeName) end
    local actor = models.make(model, { p.X, p.Y, p.Z }, size, turn, near, models.materialOf(near, component), parameter, animation, { body, weight = weight, friction = friction, bounce = bounce })
    if not actor then return end
    shine(actor, glow)
    put[#put + 1] = actor
    local feel = (weight and ', weight = ' .. weight or '') .. (friction and ', friction = ' .. friction or '') .. (bounce and ', bounce = ' .. bounce or '')
    local name = model:sub(1, #Lens.assets) == Lens.assets and ("Lens.assets .. '%s'"):format(model:sub(#Lens.assets + 1)) or ("'%s'"):format(model)
    print(("For every level, add to the list: { model = %s, at = { %.0f, %.0f, %.0f }, size = %s, turn = %s, like = '%s'%s%s%s },")
      :format(name, p.X, p.Y, p.Z, size, turn, System.GetObjectName(near), animation ~= nil and (type(animation) == 'string' and ", animation = '%s'" or ', animation = %s'):format(animation) or '', glow ~= 1 and ', glow = ' .. glow or '',
        (body ~= 'still' and (", body = '%s'"):format(body) or '') .. feel))
  end)
  Lens.onKey(backKey, function()
    if #put > 0 then models.take(table.remove(put)) end
  end)
end

function onDisable()
  while #put > 0 do models.take(table.remove(put)) end
  while #kept > 0 do models.take(table.remove(kept)) end
end
