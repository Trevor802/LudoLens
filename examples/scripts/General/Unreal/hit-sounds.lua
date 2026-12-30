-- H gives the object under the mouse a sound for when it hits something, H again takes it away.
-- Try it with the models of drop-model.lua: the harder they land, the louder it is.
-- See watch-collisions.lua for how the engine tells about hits.

local sound = 'C:/Windows/Media/Windows Ding.wav'   -- or your own: Lens.assets .. '/General/hit.wav'
local soundKey = 'H'
local loudest = 600   -- the change of speed, in centimetres per second, that gives full volume

local System = Lens.class('Engine.KismetSystemLibrary')
local Primitive = Lens.class('Engine.PrimitiveComponent')
local heard = {}   -- by path

local function ask(actor)
  local before = {}
  for _, c in pairs(actor:K2_GetComponentsByClass(Lens.typeof(Primitive))) do
    before[#before + 1] = { c, c.BodyInstance.bNotifyRigidBodyCollision }
    c:SetNotifyRigidBodyCollision(true)
  end
  return before
end

local function forget(path)
  for _, b in ipairs(heard[path].before) do
    pcall(function() b[1]:SetNotifyRigidBodyCollision(b[2]) end)   -- it may be gone by now
  end
  heard[path] = nil
end

function onEnable()
  Lens.hook(Lens.class('Engine.Actor'), 'ReceiveHit', function(call)
    if next(heard) == nil then return end   -- the hook is for all actors
    local one = heard[System.GetPathName(call.self)]
    if not one then return end
    -- What lies on something hits it again and again: only the first counts, until it has let go for a moment.
    local now, before = getTickCount(), one.last
    one.last = now
    if now - before < 80 then return end
    local n = call.args[7]   -- NormalImpulse
    local strength = math.min(1, (n.X ^ 2 + n.Y ^ 2 + n.Z ^ 2) ^ 0.5 / one.mass / loudest)
    if strength < 0.03 then return end
    -- A little higher or lower each time, so that it does not sound like a machine.
    Lens.play(sound, { on = call.self, near = one.near, volume = strength, pitch = 0.9 + math.random() * 0.2 })
  end)

  Lens.onKey(soundKey, function(hit)
    if not hit then return print('nothing solid there') end
    local path, name = System.GetPathName(hit.object), System.GetObjectName(hit.object)
    if heard[path] then
      forget(path)
      return print(name .. ' is silent again')
    end
    local found, mass = pcall(function() return hit.component:GetMass() end)
    heard[path] = { near = hit.distance / 2, last = 0, mass = found and mass > 0 and mass or 1, before = ask(hit.object) }
    print(name .. ' can be heard now')
  end)
end

function onDisable()
  for path in pairs(heard) do forget(path) end
end
