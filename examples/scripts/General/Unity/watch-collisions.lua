-- C tells in the log what touches the object under the mouse from now on, C again ends it.
-- Works with objects of the game and with models that scripts have made, such as those of drop-model.lua.

local watchKey = 'C'

local collisions = require('unity-collisions')
local watches = {}   -- by the number of the object

function onEnable()
  Lens.onKey(watchKey, function(hit)
    if not hit then return print('nothing solid there') end
    local id, name = hit.object:GetInstanceID(), hit.object.name
    if watches[id] then
      watches[id].remove()
      watches[id] = nil
      return print('no longer watching ' .. name)
    end
    local watch, problem = collisions.watch(hit.object, {
      began = function(contact)
        -- Here is the place for what should happen, such as a sound, points or another object.
        print(name .. ' is touched by ' .. (contact.object and contact.object.name or 'something') .. (contact.impulse and (', strength %.1f'):format(contact.impulse) or ''))
      end,
      ended = function(contact) print(name .. ' is no longer touched by ' .. (contact.object and contact.object.name or 'something that is gone')) end,
    })
    if not watch then return print(problem) end
    watches[id] = watch
    print('watching ' .. name)
  end)
end

function onDisable()
  for _, watch in pairs(watches) do watch.remove() end
end
