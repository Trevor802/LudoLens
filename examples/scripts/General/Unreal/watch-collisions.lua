-- C tells in the log what touches the object under the mouse from now on, C again ends it.
-- Works with objects of the game and with models that scripts have made, such as those of drop-model.lua.
--
-- The engine calls these functions of every actor, and they can be hooked like all others:
--   ReceiveHit                    it hits something solid; again and again for as long as they press against each other
--   ReceiveActorBeginOverlap      something gets into it that it does not stop, such as the player into a trigger
--   ReceiveActorEndOverlap        and leaves it
-- A component says whether it wants to be told: SetNotifyRigidBodyCollision for hits of what physics moves, and
-- SetGenerateOverlapEvents, on both sides, for the others.

local watchKey = 'C'

local System = Lens.class('Engine.KismetSystemLibrary')
local Actor, Primitive = Lens.class('Engine.Actor'), Lens.class('Engine.PrimitiveComponent')
local watched = {}   -- by name: the actor, what it was like before, and what has hit it lately

local function nameOf(object) return object and System.GetObjectName(object) or 'something' end

local function ask(actor)
  local before = {}
  for _, c in pairs(actor:K2_GetComponentsByClass(Lens.typeof(Primitive))) do
    before[#before + 1] = { c, c.BodyInstance.bNotifyRigidBodyCollision, c:GetGenerateOverlapEvents() }
    c:SetNotifyRigidBodyCollision(true)
    c:SetGenerateOverlapEvents(true)
  end
  return before
end

local function forget(name)
  for _, b in ipairs(watched[name].before) do
    pcall(function()   -- it may be gone by now
      b[1]:SetNotifyRigidBodyCollision(b[2])
      b[1]:SetGenerateOverlapEvents(b[3])
    end)
  end
  watched[name] = nil
end

function onEnable()
  -- Hooks are for all actors, so each looks first whether it is about one of those.
  local function on(event, tell)
    Lens.hook(Actor, event, function(call)
      if next(watched) == nil then return end
      local one = watched[System.GetPathName(call.self)]
      if one then tell(one, call.args) end
    end)
  end

  on('ReceiveHit', function(one, args)   -- MyComp, Other, OtherComp, bSelfMoved, HitLocation, HitNormal, NormalImpulse, Hit
    local other, now = nameOf(args[2]), getTickCount()
    local last = one.hits[other]
    one.hits[other] = now
    if last and now - last < 500 then return end   -- still the same one
    -- Here is the place for what should happen, such as a sound, points or another object.
    local n = args[7]
    print(('%s hits %s, strength %.0f'):format(one.name, other, (n.X ^ 2 + n.Y ^ 2 + n.Z ^ 2) ^ 0.5))
  end)
  on('ReceiveActorBeginOverlap', function(one, args) print(nameOf(args[1]) .. ' gets into ' .. one.name) end)
  on('ReceiveActorEndOverlap', function(one, args) print(nameOf(args[1]) .. ' leaves ' .. one.name) end)

  Lens.onKey(watchKey, function(hit)
    if not hit then return print('nothing solid there') end
    local path, name = System.GetPathName(hit.object), nameOf(hit.object)
    if watched[path] then
      forget(path)
      return print('no longer watching ' .. name)
    end
    watched[path] = { name = name, hits = {}, before = ask(hit.object) }
    print('watching ' .. name)
  end)
end

function onDisable()
  for path in pairs(watched) do forget(path) end
end
