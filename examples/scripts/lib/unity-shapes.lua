-- Reads the shapes that a Unity game uses for collisions, in 3D and 2D, and shows them:
-- local view = require('unity-shapes').view()       see collision-view.lua
-- Terrain is left out. Of a mesh that the game does not let anybody read, only the box around it is known.

local lines, simple = require('shape-lines'), require('model-shapes')
local shapes = {}
local most = 6000   -- triangles; a mesh with more of them is shown as a box

local function try(f, ...)
  local ok, result = pcall(f, ...)
  if ok then return result end
end
local function class(name) return try(Lens.class, 'UnityEngine.' .. name) end
local function list(array, f)
  local out = {}
  for _, v in pairs(array) do out[#out + 1] = f and f(v) or v end
  return out
end

-- Everything is drawn along the axes of the object, which also scale it. Balls stay round, though, so for them the scale is undone.
local function scaled(center, scale)
  local x, y, z = center.x, center.y, center.z or 0
  local a, b, c = 1 / scale[1], 1 / scale[2], 1 / scale[3]
  return function(u, v, w) return x + u * a, y + v * b, z + w * c end
end
local function scaleOf(collider)
  local s = collider.transform.lossyScale
  local function size(v) return math.max(math.abs(v), 1e-6) end
  return { size(s.x), size(s.y), size(s.z) }
end

local function boxAround(bounds, out)
  local c, e = bounds.m_Center, bounds.m_Extents
  lines.box(out, function(x, y, z) return c.x + x, c.y + y, c.z + z end, e.x, e.y, e.z)
  return out
end

local meshes = {}   -- by number: reading one takes a while, and many objects share it
local function ofMesh(mesh, convex)
  local key = mesh:GetInstanceID() .. (convex and ' convex' or '')
  local known = meshes[key]
  if known then return known.lines, known.rough end
  local out, done = {}, false
  if try(function() return mesh.isReadable end) ~= false and mesh.vertexCount <= most * 3 then
    done = try(function()
      local points = list(mesh.vertices, function(p) return { p.x, p.y, p.z } end)
      if #points == 0 then return false end
      if convex then
        if #points > 64 then
          local flat = {}
          for _, p in ipairs(points) do table.move(p, 1, 3, #flat + 1, flat) end
          points = simple.furthest(flat, 0)
        end
        return lines.hull(out, nil, points)
      end
      local triangles = list(mesh.triangles, function(i) return i + 1 end)
      if #triangles == 0 or #triangles > most * 3 then return false end
      lines.mesh(out, nil, points, triangles)
      return true
    end)
  end
  if not done then out = boxAround(mesh.bounds, {}) end
  meshes[key] = { lines = out, rough = not done }
  return out, not done
end

local readers = {}
function readers.BoxCollider(c, out)
  local s = c.size
  lines.box(out, scaled(c.center, { 1, 1, 1 }), s.x / 2, s.y / 2, s.z / 2)
end
function readers.SphereCollider(c, out)
  local s = scaleOf(c)
  lines.sphere(out, scaled(c.center, s), c.radius * math.max(s[1], s[2], s[3]))
end
local function capsule(c, out, axis)
  local s = scaleOf(c)
  local radius = c.radius * math.max(s[axis % 3 + 1], s[(axis + 1) % 3 + 1])
  lines.capsule(out, scaled(c.center, s), radius, math.max(0, c.height * s[axis] / 2 - radius), axis)
end
function readers.CapsuleCollider(c, out) capsule(c, out, c.direction + 1) end
function readers.CharacterController(c, out) capsule(c, out, 2) end
function readers.MeshCollider(c, out)
  local mesh = c.sharedMesh
  if not mesh then return end
  return ofMesh(mesh, c.convex)
end
function readers.TerrainCollider() end

function readers.BoxCollider2D(c, out)
  local s = c.size
  lines.path(out, scaled(c.offset, { 1, 1, 1 }), { { -s.x / 2, -s.y / 2 }, { s.x / 2, -s.y / 2 }, { s.x / 2, s.y / 2 }, { -s.x / 2, s.y / 2 } }, true)
end
function readers.CircleCollider2D(c, out)
  local s = scaleOf(c)
  lines.arc(out, scaled(c.offset, s), c.radius * math.max(s[1], s[2]), 1, 2, 0, 4)
end
function readers.CapsuleCollider2D(c, out)
  local s, size = scaleOf(c), c.size
  local wide, high = size.x * s[1], size.y * s[2]
  local put, lying = scaled(c.offset, s), tostring(c.direction):find('Horizontal') or c.direction == 1
  if lying then wide, high = high, wide end
  local r, half = wide / 2, math.max(0, high - wide) / 2
  local function place(x, y, z) if lying then return put(y, x, z) end return put(x, y, z) end
  lines.arc(out, place, r, 1, 2, 0, 2, half, 2)
  lines.arc(out, place, r, 1, 2, 2, 4, -half, 2)
  lines.path(out, place, { { r, -half }, { r, half } })
  lines.path(out, place, { { -r, -half }, { -r, half } })
end
local function flat(p) return { p.x, p.y } end
function readers.PolygonCollider2D(c, out)
  for i = 0, c.pathCount - 1 do lines.path(out, scaled(c.offset, { 1, 1, 1 }), list(c:GetPath(i), flat), true) end
end
function readers.EdgeCollider2D(c, out)
  lines.path(out, scaled(c.offset, { 1, 1, 1 }), list(c.points, flat))
end
function readers.CompositeCollider2D(c, out)
  for i = 0, c.pathCount - 1 do
    local room = Lens.class('System.Array').CreateInstance(Lens.typeof(Lens.class('UnityEngine.Vector2')), c:GetPathPointCount(i))
    c['GetPath(Int32,Vector2[])'](c, i, room)
    lines.path(out, nil, list(room, flat), tostring(c.geometryType):find('Polygons') or c.geometryType == 1)
  end
end
function readers.TilemapCollider2D(c, out)
  if try(function() return c.composite end) or try(function() return c.usedByComposite end) then return end   -- that one has the shapes
  error('not known')
end

local function kindOf(c, is2D)
  if try(function() return c.isTrigger end) then return 'zone' end   -- a game may have been built without it
  local body = try(function() return c.attachedRigidbody end)
  if not body then return 'still' end
  local fixed = try(function() return body.isKinematic end)
  if is2D and fixed == nil then fixed = try(function() return body.bodyType end) ~= 0 end
  return fixed and 'still' or 'loose'
end

local reader = {}

function reader.key(object) return object:GetInstanceID() end

function reader.of(object)
  local out = {}
  for _, name in ipairs { 'Collider', 'Collider2D' } do
    local c = class(name)
    if c then table.move(list(object['GetComponentsInChildren(Type)'](object, Lens.typeof(c))), 1, 1000, #out + 1, out) end
  end
  return out
end

local function camera()
  local Camera = Lens.class('UnityEngine.Camera')
  local c = Camera.main
  if not c then for _, other in ipairs(Lens.instances(Camera)) do if other.isActiveAndEnabled and (not c or other.depth > c.depth) then c = other end end end
  return c and c.transform.position
end

function reader.near(radius)
  local out, p = {}, camera()
  if not p then return out end
  local Physics, Physics2D = class('Physics'), class('Physics2D')
  local found = Physics and (try(function() return Physics['OverlapSphere(Vector3,Single,Int32,QueryTriggerInteraction)'](p, radius, -1, 2) end)   -- 2: zones as well
    or try(function() return Physics['OverlapSphere(Vector3,Single,Int32)'](p, radius, -1) end) or try(function() return Physics['OverlapSphere(Vector3,Single)'](p, radius) end))
  if found then out = list(found) end
  found = Physics2D and (try(function() return Physics2D['OverlapCircleAll(Vector2,Single,Int32)']({ p.x, p.y }, radius, -1) end)
    or try(function() return Physics2D['OverlapCircleAll(Vector2,Single)']({ p.x, p.y }, radius) end))
  if found then table.move(list(found), 1, 1000, #out + 1, out) end
  if #out > 0 then return out end
  -- Games leave out what they do not use. Then all colliders are looked at.
  for _, name in ipairs { 'Collider', 'Collider2D' } do
    local c = class(name)
    for _, collider in ipairs(c and Lens.instances(c) or {}) do
      local q = try(function() return collider.transform.position end)
      if q and (q.x - p.x) ^ 2 + (q.y - p.y) ^ 2 + (name == 'Collider' and (q.z - p.z) ^ 2 or 0) < radius ^ 2 then out[#out + 1] = collider end
    end
  end
  return out
end

function reader.read(c)
  if not c.enabled or not c.gameObject.activeInHierarchy then return {} end
  local name = tostring(Lens.classof(c)):match('([%w_]+)$')
  local is2D = name:find('2D') ~= nil
  local out, rough = {}, false
  local kind = kindOf(c, is2D)
  local ok, other, only = pcall(function()
    local f = readers[name] or error('not known')
    return f(c, out)
  end)
  if ok then
    if other then out, rough = other, only end
    if #out == 0 then return {} end
    return { { out, on = c, kind = kind, rough = rough or nil } }
  end
  -- The box that the engine reports lies along the axes of the world, so it has to be asked again and again.
  local function now() return boxAround(c.bounds, {}) end
  local box = try(now)
  return box and { { box, kind = kind, rough = true, now = now } } or {}
end

shapes.read = reader.read
function shapes.view() return require('collision-view')(reader) end

return shapes
