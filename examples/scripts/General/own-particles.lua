-- Z makes particles at the place under the mouse: sparks, then smoke, then fire, then sparks again.
-- They are made by this script, so they look the same in every game. Change the numbers, save, and press Z again.
-- All options are explained in lib/particles.lua; play-effects.lua shows effects that the game brings.

local key = 'Z'
local particles = require('particles')

-- Lengths are parts of the distance to the camera, so that they can be seen as well in games that are looked at from far away.
-- In a script for one game, write metres in Unity and centimetres in Unreal.
local recipes = {
  function(distance)
    return {
      burst = 60, life = { 0.4, 1 }, size = { 0.012 * distance, 0.003 * distance }, speed = { 0.2 * distance, 0.6 * distance },
      spread = 60, gravity = distance, glow = true, colour = { { 1, 0.9, 0.5 }, { 1, 0.4, 0.1, 0 } },
    }
  end,
  function(distance)
    return {
      rate = 15, seconds = 5, life = { 1.5, 2.5 }, size = { 0.04 * distance, 0.2 * distance }, speed = 0.1 * distance,
      spread = 15, spin = { 10, 60 }, colour = { { 0.6, 0.6, 0.6, 0 }, { 0.5, 0.5, 0.5, 0.5 }, { 0.3, 0.3, 0.3, 0 } },
    }
  end,
  function(distance)
    return {
      rate = 60, seconds = 5, life = { 0.4, 0.9 }, size = { 0.08 * distance, 0.01 * distance }, speed = { 0.1 * distance, 0.25 * distance },
      spread = 12, radius = 0.03 * distance, glow = true, colour = { { 1, 0.6, 0.15, 0.8 }, { 1, 0.2, 0.02, 0 } },
    }
  end,
}
local number = 0

function onEnable()
  Lens.onKey(key, function(hit)
    if not hit then return print('nothing solid there') end
    number = number % #recipes + 1
    local options = recipes[number](hit.distance)
    options.at = hit.point
    options.closer = 0.03 * hit.distance   -- in front of the ground, not half inside it
    local effect, problem = particles.start(options)
    if not effect then print(problem) end
  end)
end

function onDisable()
  particles.close()
end
