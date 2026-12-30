-- Tries the effects that the game has: smoke, sparks, explosions. X goes to the next one and writes its name to the log,
-- G shows it at the place under the mouse. Put the name you like into your own script:
--   require('game-effects').play('Dust Hit 1', { at = hit.point })

local wanted = ''   -- only names with this in them, such as 'smoke' or 'fire'. '': all
local size = 1      -- 2: twice as large
local showKey, nextKey = 'G', 'X'

local effects = require('game-effects')
local names, number, showing = {}, 1, nil

local function choose(n)
  -- Asked again each time, because another level has others.
  names = effects.find(wanted)
  if #names == 0 then return print('the game has no effects with "' .. wanted .. '" in their name here') end
  number = (n - 1) % #names + 1
  print(number .. ' of ' .. #names .. ': ' .. names[number])
end

function onEnable()
  choose(1)

  Lens.onKey(nextKey, function() choose(number + 1) end)

  Lens.onKey(showKey, function(hit)
    if not hit then return print('nothing solid there') end
    if not names[number] then return end
    if showing then showing.remove() end   -- some go on until they are taken away
    local problem
    showing, problem = effects.play(names[number], { at = hit.point, size = size })
    if not showing then print(problem) end
  end)
end

function onDisable()
  effects.close()
end
