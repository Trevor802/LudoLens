-- P drops a 3D model from above where the mouse points, O pushes the one under the mouse away, K takes all away.
-- They fall, land on what is solid in the level and on each other. All of them disappear when the script stops.
--
-- Import a GLB, FBX or OBJ file in the Assets list, press "Copy path" there, and paste it below. The material is made like
-- that of the object under the mouse. In games made in 2D, models fall in 2D.
-- To put one into every level, use import-model.lua with body = 'loose'.

local model = Lens.assets .. '/General/model.glb'
local size, turn = 1, 0          -- how much larger, and how far it is turned, in degrees
local height, push = 3, 6        -- how far above the ground it starts, and how fast it moves when pushed
local layer = nil                -- if it falls through the ground: another number from 0 to 31; nil: guess
local weight, friction, bounce = nil, 0.6, nil   -- kilograms; 0 like ice, 1 like rubber; 0 to 1. nil: as the game has it
local likeName = nil             -- the object whose material to use; nil: the one under the mouse
local dropKey, pushKey, backKey = 'P', 'O', 'K'

local models = require('unity-models')
local dropped = {}

-- What falls has a component of the engine that moves it.
local function mover(object)
  for _, class in ipairs { 'UnityEngine.Rigidbody', 'UnityEngine.Rigidbody2D' } do
    local ok, found = pcall(function() return object:GetComponent(Lens.typeof(Lens.class(class))) end)
    if ok and found then return found end
  end
end

-- In 2D the side that is hit is not known: it goes away from the half that the mouse is on.
local function middle(object)
  local shape = object:GetComponentInChildren(Lens.typeof(Lens.class('UnityEngine.Collider2D')))
  local ok, bounds = pcall(function() return shape.bounds end)   -- a game may have been built without it
  return ok and bounds.m_Center.x or object.transform.position.x
end

local function setSpeed(body, speed)
  if not body then return print('it does not fall yet') end
  if not pcall(function() body.linearVelocity = speed end) then body.velocity = speed end   -- its name before Unity 6
end

function onEnable()
  Lens.onKey(dropKey, function(hit)
    if not hit then return print('nothing solid there') end
    local like
    if likeName then like = models.rendererNamed(likeName) else like = models.rendererOf(hit) end
    if not like then return print((likeName or tostring(hit.object)) .. ' has no material to use; point at something else, or change likeName') end
    local p, ground = models.groundOf(hit, height)
    local made = models.make(model, { p.x, p.y + height, p.z }, size, turn, like, nil, nil, { 'loose', weight = weight, friction = friction, bounce = bounce }, layer or ground)
    if not made then return end
    dropped[#dropped + 1] = made
    if made.layer then print('its layer is ' .. made.layer) end   -- some games take half a second to find one
  end)

  Lens.onKey(pushKey, function(hit)
    if not hit then return print('nothing solid there') end
    for _, made in ipairs(dropped) do
      if made.object == hit.object then
        local n = hit.normal   -- points out of the side that is hit
        if tostring(Lens.classof(hit.component)):find('2D') then return setSpeed(mover(made.object), { middle(made.object) < hit.point.x and -push or push, push / 2 }) end
        return setSpeed(mover(made.object), { -n.x * push, -n.y * push + push / 3, -n.z * push })
      end
    end
    print('that is none of the models; point at one')
  end)

  Lens.onKey(backKey, onDisable)
end

function onDisable()
  while #dropped > 0 do models.take(table.remove(dropped)) end
end
