-- Tells when something touches an object of a Unity game:
-- local collisions = require('unity-collisions')
-- local watch = collisions.watch(object, {
--   began = function(contact) end,   -- something starts to touch it, or gets into it if it is a trigger
--   ended = function(contact) end,   -- it does not any more
-- })
-- watch.remove()                     -- also happens when the script stops
--
-- `object` is a GameObject with colliders, its own or of objects inside it. A contact has:
--   .object .collider    what touches it; both nil if that has been destroyed
--   .normal              { x, y, z }, points from there to the object; may be nil
--   .point .impulse      where, and how strong the hit was; only if watch.exact is true
-- watch.exact            true: the engine reports every contact (3D, since Unity 2022.3, if the game has kept that function).
--                        false: this looks 50 times a second, and may miss what touches only for a moment
--
-- Unity sends its own events, such as OnCollisionEnter, only to C# classes that have a method for them. To get those that a
-- class of the game receives, hook that method.

local Physics = Lens.class('UnityEngine.Physics')
local collisions = {}
local P = targetIs64Bit() and 8 or 4
local reach = 0.03   -- how close things are that touch: engines leave a little space between them

local function try(f, ...)
  local ok, result = pcall(f, ...)
  if ok then return result end
end

local function number(at)   -- 32 bits with a sign
  local n = readInteger(at) or 0
  return n >= 0x80000000 and n - 0x100000000 or n
end
local function half(at) return (readSmallInteger(at) or 0) & 0xFFFF end
local function vector(at) return { x = readFloat(at), y = readFloat(at + 4), z = readFloat(at + 8) } end

local function collidersOf(object, flat)
  local class = Lens.class(flat and 'UnityEngine.Collider2D' or 'UnityEngine.Collider')
  local out = {}
  for _, collider in pairs(object['GetComponentsInChildren(Type)'](object, Lens.typeof(class))) do out[#out + 1] = collider end
  return out
end

local function call(f, contact)
  if not f then return end
  local ok, problem = pcall(f, contact)
  if not ok then print('error in what watches a collision: ' .. tostring(problem)) end
end

-- ---- what the engine reports ----
-- After each step of physics, the engine calls Physics.OnSceneContact(scene, buffer, count). The buffer has a ContactPairHeader
-- for each two bodies, which leads to a ContactPair for each two colliders, and that to the points where they touch.
local watched, count, hook = {}, 0, nil   -- by the number of a collider

local function colliderBy(id)
  return try(function() return Physics.GetColliderByInstanceID(id) end)
end

local function read(buffer, headers)
  local found = {}
  for h = 0, headers - 1 do
    local header = buffer + h * (P == 8 and 40 or 32)
    local pairs = readPointer(header + 8)
    for k = 0, (readInteger(header + 8 + P) or 0) - 1 do
      local at = pairs + k * (P == 8 and 40 or 32)
      local one, two = number(at), number(at + 4)
      if watched[one] or watched[two] then
        local contact = { events = half(at + 14 + P), impulse = vector(at + 16 + P) }
        local points = readInteger(at + 8 + P) or 0
        if points > 0 then
          local first = readPointer(at + 8)
          contact.point, contact.normal = vector(first), vector(first + 16)   -- the normal points to the first collider
        end
        found[#found + 1] = { one, two, contact }
      end
    end
  end
  return found
end

-- `mine` and `other` are the numbers of the colliders. Something with several is told once.
local function tell(watch, mine, other, from, flip)
  local n, i = from.normal, from.impulse
  local contact = { point = from.point, impulse = (i.x * i.x + i.y * i.y + i.z * i.z) ^ 0.5, normal = n and flip and { x = -n.x, y = -n.y, z = -n.z } or n }
  local parts = watch.touching[other]
  local f
  if from.events & 12 ~= 0 then   -- 4: new, 8: as before
    if parts then parts[mine] = true return end
    watch.touching[other] = { [mine] = true }
    f, watch.seen[other] = watch.began, contact
  elseif from.events & 16 ~= 0 and parts then   -- lost
    parts[mine] = nil
    if next(parts) then return end
    watch.touching[other] = nil
    f, watch.seen[other] = watch.ended, nil
  else return end
  contact.collider = colliderBy(other)
  contact.object = contact.collider and contact.collider.gameObject
  call(f, contact)
end

local function onContacts(c)
  if c.args[3] == 0 then return end
  for _, f in ipairs(read(c.args[2], c.args[3])) do   -- all is read before anything is told
    local one, two, contact = f[1], f[2], f[3]
    if watched[one] and watched[one] ~= watched[two] then tell(watched[one], one, two, contact, false) end
    if watched[two] and watched[one] ~= watched[two] then tell(watched[two], two, one, contact, true) end
  end
end

local function isGone(contact)
  return not pcall(function() return contact.collider.gameObject.name end)
end

-- The engine does not tell when something disappears that is touching.
local function lookForGone(watch)
  for other, contact in pairs(watch.seen) do
    if watch.seen[other] and isGone(contact) then
      watch.touching[other], watch.seen[other] = nil, nil
      contact.collider, contact.object = nil, nil
      call(watch.ended, contact)
    end
  end
end

local function listen(watch, colliders)
  for _, collider in ipairs(colliders) do
    if try(function() return collider.isTrigger end) then return false end   -- these have no contacts
    collider.providesContacts = true
  end
  if not hook then hook = Lens.hook(Physics, 'OnSceneContact', onContacts) end
  watch.touching, watch.ids = {}, {}
  for _, collider in ipairs(colliders) do
    local id = collider:GetInstanceID()
    watched[id] = watch
    watch.ids[#watch.ids + 1] = id
  end
  count = count + 1
  return true
end

local function stopListening(watch)
  for _, id in ipairs(watch.ids) do watched[id] = nil end
  count = count - 1
  if count == 0 then hook.remove() hook = nil end
end

-- ---- or looking oneself ----
local shifts = { { 0, 0, 0 }, { 0, -reach, 0 }, { 0, reach, 0 }, { -reach, 0, 0 }, { reach, 0, 0 }, { 0, 0, -reach }, { 0, 0, reach } }

local function near(center, size)   -- all that is in a box; games leave out some of the forms of this function
  local still = { x = 0, y = 0, z = 0, w = 1 }
  return try(function() return Physics['OverlapBox(Vector3,Vector3,Quaternion,Int32,QueryTriggerInteraction)'](center, size, still, -1, 1) end)   -- 1: no triggers
    or try(function() return Physics['OverlapBox(Vector3,Vector3,Quaternion,Int32)'](center, size, still, -1) end)
    or try(function() return Physics['OverlapBox(Vector3,Vector3,Quaternion)'](center, size, still) end)
    or Physics['OverlapBox(Vector3,Vector3)'](center, size)
end

-- Whether two colliders touch, and the direction in which the first would have to go.
local function meets(one, two, trigger)
  local a, b = one.transform, two.transform
  local p, turned = a.position, a.rotation
  local from, how = b.position, b.rotation
  for i, s in ipairs(shifts) do
    local inside, way, depth = Physics.ComputePenetration(one, { p.x + s[1], p.y + s[2], p.z + s[3] }, turned, two, from, how)
    if inside then
      if i == 1 and depth > 0.2 and not trigger then return end   -- they pass through each other
      return way
    end
    if trigger then return end
  end
end

local function look(watch)
  local now, own = {}, {}
  for _, collider in ipairs(watch.colliders) do own[collider:GetInstanceID()] = true end
  local function add(other, normal)
    local id = other:GetInstanceID()
    if not own[id] and not now[id] then now[id] = { collider = other, object = other.gameObject, normal = normal } end
  end
  for _, collider in ipairs(watch.colliders) do
    if watch.flat then
      local n = collider['GetContacts(Collider2D[])'](collider, watch.room)
      for i = 0, n - 1 do if not watch.room[i].isTrigger then add(watch.room[i]) end end
    else
      local bounds, trigger = collider.bounds, collider.isTrigger
      local c, e = bounds.m_Center, bounds.m_Extents
      for _, other in pairs(near(c, { e.x + reach, e.y + reach, e.z + reach })) do
        if not own[other:GetInstanceID()] and not other.isTrigger then
          local way = meets(collider, other, trigger)
          if way then add(other, way) end
        end
      end
    end
  end
  local before = watch.seen
  watch.seen = now
  for id, contact in pairs(before) do if not now[id] then
    if isGone(contact) then contact.collider, contact.object = nil, nil end
    call(watch.ended, contact)
  end end
  for id, contact in pairs(now) do if not before[id] and not watch.over then call(watch.began, contact) end end
end

-- `how`: 'look' does not use what the engine reports.
function collisions.watch(object, on, how)
  local watch = { began = on.began, ended = on.ended, seen = {} }
  local colliders = try(collidersOf, object, false) or {}
  if #colliders == 0 then colliders, watch.flat = try(collidersOf, object, true) or {}, true end
  if #colliders == 0 then return nil, tostring(object) .. ' has no colliders' end
  watch.colliders = colliders
  watch.exact = not watch.flat and how ~= 'look' and try(listen, watch, colliders) or false

  function watch.remove()
    if watch.over then return end
    watch.over = true
    if watch.exact then stopListening(watch) end
    if watch.timer then watch.timer.destroy() end
  end

  if watch.flat then watch.room = Lens.class('System.Array').CreateInstance(Lens.typeof(Lens.class('UnityEngine.Collider2D')), 64) end
  watch.timer = createTimer()
  watch.timer.Interval = watch.exact and 200 or 20
  watch.timer.OnTimer = function()
    local ok, problem = pcall(watch.exact and lookForGone or look, watch)
    local there = pcall(function() return object.name end)
    if ok and there then return end
    if there then print('cannot watch ' .. tostring(object) .. ': ' .. tostring(problem)) end
    watch.remove()   -- also if the object is gone
  end
  return watch
end

return collisions
