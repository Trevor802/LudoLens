-- M plays a sound at the place under the mouse. L starts and ends music that is the same everywhere.
-- Walk around, or turn: the sound gets quieter with distance and moves from ear to ear.
--
-- These two come with Windows. For your own, import WAV or MP3 files in the Assets list, press "Copy path" and paste it here.
local sound = 'C:/Windows/Media/chimes.wav'
local music = 'C:/Windows/Media/Alarm01.wav'

local soundKey, musicKey = 'M', 'L'
local song

function onEnable()
  Lens.onKey(soundKey, function(hit)
    if not hit then return print('nothing solid there') end
    -- near: up to this distance it is as loud as can be. Half the way to the camera, so that it can also be heard in
    -- games that are seen from far away. Without it: 2 metres.
    Lens.play(sound, { at = hit.point, near = hit.distance / 2 })
  end)

  Lens.onKey(musicKey, function()
    if song then
      song.stop()
      song = nil
    else
      song = Lens.play(music, { loop = true, volume = 0.4 })
    end
  end)
end

-- Sounds end with the script, so there is no onDisable().
