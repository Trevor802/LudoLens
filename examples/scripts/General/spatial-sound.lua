-- U puts a sound that goes on and on at the place under the mouse, U again takes it away.
-- Walk around it, and behind a wall: it is played by the game itself, so it gets dull there, and the volume settings of the
-- game change it. play-sound.lua does without the game, which works everywhere but knows nothing of walls.

local sound = 'C:/Windows/Media/Alarm01.wav'   -- or your own: Lens.assets .. '/General/engine.wav'
local soundKey = 'U'

local sounds = require('game-sounds')
local playing

function onEnable()
  local ready, problem = sounds.load(sound)
  if not ready then print('this game cannot play it itself, so walls will not matter: ' .. problem) end

  Lens.onKey(soundKey, function(hit)
    if playing and playing.playing() then
      playing.stop()
      playing = nil
      return
    end
    if not hit then return print('nothing solid there') end
    -- near: up to this distance it is as loud as can be. Half the way to the camera, as in play-sound.lua.
    local options = { at = hit.point, near = hit.distance / 2, loop = true }
    playing, problem = sounds.play(sound, options)
    if not playing then
      print(problem)
      playing = Lens.play(sound, options)
    end
  end)
end

function onDisable()
  sounds.close()
end
