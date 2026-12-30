-- H gives the object under the mouse a sound for when something hits it, H again takes it away.
-- Try it with the models of drop-model.lua: the harder they land, the louder it is.

local sound = 'C:/Windows/Media/Windows Ding.wav'   -- or your own: Lens.assets .. '/General/hit.wav'
local soundKey = 'H'
local loudest = 6   -- the change of speed, in metres per second, that gives full volume

local collisions = require('unity-collisions')
local Rigidbody = Lens.class('UnityEngine.Rigidbody')
local watches = {}   -- by the number of the object

function onEnable()
  Lens.onKey(soundKey, function(hit)
    if not hit then return print('nothing solid there') end
    local object, near = hit.object, hit.distance / 2
    local id, name, last = object:GetInstanceID(), object.name, 0
    if watches[id] then
      watches[id].remove()
      watches[id] = nil
      return print(name .. ' is silent again')
    end
    local found, body = pcall(function() return object['GetComponent(Type)'](object, Lens.typeof(Rigidbody)) end)
    local mass = found and body and body.mass or 1

    local watch, problem = collisions.watch(object, {
      began = function(contact)
        local now = getTickCount()
        if now - last < 80 then return end   -- several corners at once are one hit
        last = now
        -- Not every game tells how strong a hit was; see watch.exact in unity-collisions.lua.
        local strength = contact.impulse and math.min(1, contact.impulse / mass / loudest) or 0.6
        if strength < 0.03 then return end
        -- A little higher or lower each time, so that it does not sound like a machine.
        Lens.play(sound, { on = object, near = near, volume = strength, pitch = 0.9 + math.random() * 0.2 })
      end,
    })
    if not watch then return print(problem) end
    watches[id] = watch
    print(name .. ' can be heard now')
  end)
end

function onDisable()
  for _, watch in pairs(watches) do watch.remove() end
end
