-- P drops a 3D model from above where the mouse points, O pushes the one under the mouse away, K takes all away.
-- They fall, land on what is solid in the level and on each other. All of them disappear when the script stops.
--
-- Import a GLB, FBX or OBJ file in the Assets list, press "Copy path" there, and paste it below. The material is made like
-- that of the object under the mouse.
-- To put one into every level, use import-model.lua with body = 'loose'.

local model = Lens.assets .. '/General/model.glb'
local size, turn = 1, 0          -- how much larger, and how far it is turned, in degrees. 1 in the file is a metre
local height, push = 300, 600    -- how far above the ground it starts, in centimetres, and how fast it moves when pushed
local weight, friction, bounce = nil, 0.6, nil   -- kilograms; 0 like ice, 1 like rubber; 0 to 1. nil: as the engine has it
local likeName = nil             -- the object whose material to use; nil: the one under the mouse
local dropKey, pushKey, backKey = 'P', 'O', 'K'

local models = require('unreal-models')
local dropped = {}

function onEnable()
  Lens.onKey(dropKey, function(hit)
    if not hit then return print('nothing solid there') end
    local p = hit.point
    local near, component = hit.object, hit.component
    if likeName then near, component = models.actorNamed(likeName), nil end
    if not near then return print('there is no ' .. likeName) end
    local actor = models.make(model, { p.X, p.Y, p.Z + height }, size, turn, near, models.materialOf(near, component), nil, nil, { 'loose', weight = weight, friction = friction, bounce = bounce })
    if actor then dropped[#dropped + 1] = actor end
  end)

  Lens.onKey(pushKey, function(hit)
    if not hit then return print('nothing solid there') end
    for _, actor in ipairs(dropped) do
      local body = models.bodyOf(actor)
      if body == hit.component then
        local n = hit.normal   -- points out of the side that is hit
        return body:AddImpulse({ X = -n.X * push, Y = -n.Y * push, Z = -n.Z * push + push / 3 }, 'None', true)   -- true: whatever its mass
      end
    end
    print('that is none of the models; point at one')
  end)

  Lens.onKey(backKey, onDisable)
end

function onDisable()
  while #dropped > 0 do models.take(table.remove(dropped)) end
end
