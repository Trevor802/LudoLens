-- F5 pauses the game and lets it go on, by stopping its time.

local key = 'F5'
local Time = Lens.class('UnityEngine.Time')
local before -- the speed while it is paused

function onEnable()
  Lens.onKey(key, function()
    if before then
      Time.timeScale, before = before, nil
    else
      before, Time.timeScale = Time.timeScale, 0
    end
  end)
end

function onDisable()
  if before then Time.timeScale = before end
end
