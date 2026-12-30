-- local blocked = require('unity-walls')        blocked(from, to, object): whether something that does not move is in between.
-- Places are { x, y, z }. `object` and what is inside it does not count, nor do characters, things that fall and zones.

local function find(name)
  local ok, class = pcall(Lens.class, name)
  if ok then return class end
end
local Physics, Physics2D = find('UnityEngine.Physics'), find('UnityEngine.Physics2D')
local Character = find('UnityEngine.CharacterController')

-- Results name a collider by its number, or in old versions of Unity hold the collider itself.
local Object = find('UnityEngine.Object')
local function colliderOf(hit, kind)
  local id = hit.m_Collider
  if type(id) ~= 'number' then return id end
  for _, look in ipairs { function() return Physics.GetColliderByInstanceID(id) end, function() return Object.FindObjectFromInstanceID(id) end } do
    local ok, found = pcall(look)
    if ok and found then return found end
  end
  for _, c in ipairs(Lens.instances(Lens.class(kind))) do if c:GetInstanceID() == id then return c end end
end

local function wall(collider, root)
  if not collider then return false end
  if collider.isTrigger or collider.attachedRigidbody then return false end
  if Character and Lens.classof(collider) == Character then return false end
  return not (root and collider.transform:IsChildOf(root))
end

local function wall2D(collider, root)
  if not collider then return false end
  if collider.isTrigger then return false end
  local body = collider.attachedRigidbody
  if body and body.bodyType == 0 then return false end   -- 0: moved by forces. The ground often has a body as well, but a fixed one
  return not (root and collider.transform:IsChildOf(root))
end

return function(from, to, object)
  local root = object and object.transform
  local d = { to[1] - from[1], to[2] - from[2], to[3] - from[3] }
  local length = (d[1] ^ 2 + d[2] ^ 2 + d[3] ^ 2) ^ 0.5
  if length < 0.2 then return false end
  local skin = 0.05   -- what a place lies on is not in between
  local function on(part) return { from[1] + d[1] * part, from[2] + d[2] * part, from[3] + d[3] * part } end
  local a, b = on(skin / length), on(1 - skin / length)
  local flat = (d[1] ^ 2 + d[2] ^ 2) ^ 0.5
  local ok, found = pcall(function()
    for _, hit in pairs(Physics['RaycastAll(Vector3,Vector3,Single)'](a, { d[1] / length, d[2] / length, d[3] / length }, length - 2 * skin)) do
      if wall(colliderOf(hit, 'UnityEngine.Collider'), root) then return true end
    end
  end)
  if ok and found then return true end
  if flat < 0.2 then return false end
  a, b = on(skin / flat), on(1 - skin / flat)
  ok, found = pcall(function()
    for _, hit in pairs(Physics2D['LinecastAll(Vector2,Vector2)']({ a[1], a[2] }, { b[1], b[2] })) do
      if wall2D(colliderOf(hit, 'UnityEngine.Collider2D'), root) then return true end
    end
  end)
  return ok and found or false
end
