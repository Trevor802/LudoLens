-- Half speed, even if the game sets its speed itself. Shows how to change an argument.

-- Change `speed` and save: the new value applies at once.
local speed = 0.5

local Time = Lens.class('UnityEngine.Time')
local hook

function onEnable()
  Time.timeScale = speed
  print('time scale is now', Time.timeScale)
  hook = Lens.hook(Time, 'set_timeScale', function(call)
    print('the game wants time scale', call.args[1])
    if call.args[1] == 1 then call.args[1] = speed end
  end)
end

function onDisable()
  hook.remove() -- or it would change this as well
  if Time.timeScale == speed then Time.timeScale = 1 end
end
