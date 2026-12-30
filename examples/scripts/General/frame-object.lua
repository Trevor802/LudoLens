-- F7 draws a frame around the object under the mouse, and removes it again.
-- The panel stays as it is, so this also works while playing.

local key = 'F7'
local framed

function onEnable()
  Lens.onKey(key, function(hit)
    local object = hit and hit.object
    if object == framed then object = nil end -- the same one again
    framed = object
    Lens.frame(framed) -- nil removes the frame
    if framed then print(framed) end
  end)
end

-- The frame disappears by itself when the script stops.
