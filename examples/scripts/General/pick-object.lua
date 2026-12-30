-- F8 opens the object under the mouse in the panel, with a frame around it.
-- While the game keeps the mouse, that is the object in the middle of the picture.

local key = 'F8' -- any other key works too: 'P', 'F3', 'Numpad5'...

function onEnable()
  Lens.onKey(key, function(hit)
    if hit then
      Lens.show(hit.object)
    else
      print('nothing solid there')
    end
  end)
end
