-- R shows a 3D model in an empty room, away from the level; R again goes back to the game. N plays its next animation.
-- The player stays in the level, where the game goes on: look for a safe place first.
--
-- Import a GLB, FBX or OBJ file in the Assets list, press "Copy path" there, and paste it below.

local model = Lens.assets .. '/General/model.glb'
local size, turn = 1, 90                      -- how much larger, and how far it is turned, in degrees. 1 in the file is a metre
local from, to = { -380, 0, 150 }, { 0, 0, 90 }   -- where the camera is and where it looks, in centimetres from the middle of the floor
local roomKey, nextKey = 'R', 'N'

local rooms, models = require('unreal-room'), require('unreal-models')
local room, actor, player, playing

local function leave()
  if actor then models.take(actor) end
  if room then room:close() end
  room, actor, player = nil, nil, nil
end

function onEnable()
  Lens.onKey(roomKey, function()
    if room then return leave() end
    local problem
    room, problem = rooms.open()
    if not room then return print(problem) end
    room:look(from, to)
    actor, player = models.make(model, room.at, size, turn, room.near)
    playing = 1
  end)
  Lens.onKey(nextKey, function()
    if not player then return end
    playing = playing % #player.names + 1
    player:play(playing)
    print('plays ' .. player.names[playing])
  end)
end

function onDisable() leave() end
