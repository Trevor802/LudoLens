-- A middle click tells what is under the mouse, where, and how far away.

function onEnable()
  Lens.onClick(function(hit)
    if not hit then print('nothing solid there') return end -- the sky, for example
    local p = hit.point -- the fields are x, y, z in Unity and X, Y, Z in Unreal
    print(hit.object, string.format('at %.1f, %.1f, %.1f, distance %.1f', p.x or p.X, p.y or p.Y, p.z or p.Z, hit.distance))
  end, { button = 'middle' }) -- 'left', 'right' or 'middle'
end

-- Add block = true to the options to keep the click from the game.
-- Lens.pick() gives the same at any time, without waiting for a click.
