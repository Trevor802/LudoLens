-- In click mode, a left click frames an object and a right click takes the frame away. F7 frames one at any time,
-- and G only during play.
-- Insert switches between the panel, click mode and the game.

local anyKey, gameKey = 'F7', 'G'

local function frame(hit)
  Lens.frame(hit and hit.object)
end

function onEnable()
  -- mode = 'click' keeps these from happening whenever you click during play.
  Lens.onClick(frame, { mode = 'click' })
  Lens.onClick(function() Lens.frame() end, { button = 'right', mode = 'click' })
  Lens.onKey(anyKey, frame)
  Lens.onKey(gameKey, frame, { mode = 'game' })
end
