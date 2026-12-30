-- T moves your character to where the mouse points, Y moves it back.

local height = 100             -- centimetres above the place, so as not to end up in the ground
local back                     -- where it was before

local function player()
  for _, controller in ipairs(Lens.instances(Lens.class('Engine.PlayerController'))) do
    if controller.Player and controller.Pawn then return controller.Pawn end
  end
end

local function move(pawn, place)
  back = pawn:K2_GetActorLocation()
  pawn:K2_SetActorLocation(place, false, true)   -- without looking for obstacles on the way
end

function onEnable()
  Lens.onKey('T', function(hit)
    local pawn = player()
    if not pawn or not hit then return end
    local p = hit.point
    move(pawn, { X = p.X, Y = p.Y, Z = p.Z + height })
  end)
  Lens.onKey('Y', function()
    local pawn = player()
    if pawn and back then move(pawn, back) end
  end)
end
