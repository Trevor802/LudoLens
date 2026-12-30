-- V shows the shapes that the object under the mouse uses for collisions, V again hides them. B does so for everything solid near the camera, N for the zones.
-- Blue: it stays where it is. Orange: physics moves it. Yellow: a zone, which notices what gets into it. Grey: the shape
-- cannot be read, and this is only the box around it. The lines are also seen through walls.

local objectKey, solidKey, zoneKey = 'V', 'B', 'N'
local radius = 1500   -- how near, in centimetres

local view = require('unreal-shapes').view()
local solid, zones = false, false

local function around()
  view.around((solid or zones) and radius or nil, { still = solid, loose = solid, zone = zones })
end

function onEnable()
  Lens.onKey(objectKey, function(hit)
    if not hit then return print('nothing solid there') end
    local shown, count = view.toggle(hit.object)
    if shown then print(('%s has %d colliders'):format(tostring(hit.object), count)) end
  end)
  Lens.onKey(solidKey, function() solid = not solid around() end)
  Lens.onKey(zoneKey, function() zones = not zones around() end)
end

function onDisable() view.remove() end
