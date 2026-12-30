-- Reads the shapes that an Unreal game uses for collisions, and shows them:
-- local view = require('unreal-shapes').view()      see collision-view.lua
-- Landscapes are left out. If a mesh collides with all of its triangles, the game usually keeps them to itself, and only the
-- box around it is known.

local lines = require('shape-lines')
local shapes = {}
local most = 6000        -- triangles
local copies = 60        -- of a mesh that is shown many times: those nearest to the camera

local System, Statics = Lens.class('Engine.KismetSystemLibrary'), Lens.class('Engine.GameplayStatics')
local Primitive = Lens.class('Engine.PrimitiveComponent')

local function try(f, ...)
  local ok, result = pcall(f, ...)
  if ok then return result end
end
local function each(array, f) for _, v in pairs(array) do f(v) end end
local Math, kinds = Lens.class('Engine.KismetMathLibrary'), {}   -- what a class is, by its name
local function is(object, name)
  local own = tostring(Lens.classof(object))
  kinds[own] = kinds[own] or {}
  if kinds[own][name] == nil then
    local class = try(Lens.class, name)
    kinds[own][name] = class ~= nil and Math.ClassIsChildOf(Statics.GetObjectClass(object), Lens.typeof(class))
  end
  return kinds[own][name]
end

-- What puts a point of a shape into the axes of what it belongs to.
local function turned(r, at)   -- a Rotator, in degrees
  local d = math.pi / 180
  local sp, cp, sy, cy, sr, cr = math.sin(r.Pitch * d), math.cos(r.Pitch * d), math.sin(r.Yaw * d), math.cos(r.Yaw * d), math.sin(r.Roll * d), math.cos(r.Roll * d)
  return function(x, y, z)
    return at.X + x * cp * cy + y * (sr * sp * cy - cr * sy) - z * (cr * sp * cy + sr * sy),
      at.Y + x * cp * sy + y * (sr * sp * sy + cr * cy) + z * (cy * sr - cr * sp * sy),
      at.Z + x * sp - y * sr * cp + z * cr * cp
  end
end
local function placed(t)   -- a Transform
  local q, at, s = t.Rotation, t.Translation, t.Scale3D
  local a, b, c, w = q.X, q.Y, q.Z, q.W
  return function(x, y, z)
    x, y, z = x * s.X, y * s.Y, z * s.Z
    local u, v, r = 2 * (b * z - c * y), 2 * (c * x - a * z), 2 * (a * y - b * x)
    return x + w * u + b * r - c * v + at.X, y + w * v + c * u - a * r + at.Y, z + w * r + a * v - b * u + at.Z
  end
end
-- The scale along each axis, which is below zero in a mirror, and the same without sign.
function shapes.scale(s)
  local out = { s.X, s.Y, s.Z, size = {} }
  for k = 1, 3 do
    if math.abs(out[k]) < 1e-6 then out[k] = 1e-6 end
    out.size[k] = math.abs(out[k])
  end
  return out
end
local function moved(all, put)
  local out = {}
  for i = 1, #all, 3 do out[i], out[i + 1], out[i + 2] = put(all[i], all[i + 1], all[i + 2]) end
  return out
end
local function scaleOf(component)
  local s = component:K2_GetComponentScale()
  return shapes.scale(s)
end
-- The object also scales what is drawn along its axes. The engine lets balls stay round, though, and makes a turned box longer
-- along its own axes, not mirrored: so `scale` is undone around the middle.
local function round(put, scale)
  local x, y, z = put(0, 0, 0)
  return function(u, v, w)
    local a, b, c = put(u, v, w)
    return x + (a - x) / scale[1], y + (b - y) / scale[2], z + (c - z) / scale[3]
  end
end

local nothing = { X = 0, Y = 0, Z = 0 }
local function straight(at) at = at or nothing return function(x, y, z) return at.X + x, at.Y + y, at.Z + z end end

-- The simple shapes of a BodySetup.
local function simpleShapes(setup, scale, out)
  local geometry, size = setup.AggGeom, scale.size
  each(geometry.BoxElems, function(e) lines.box(out, round(turned(e.Rotation, e.Center), scale), e.X / 2 * size[1], e.Y / 2 * size[2], e.Z / 2 * size[3]) end)
  each(geometry.SphereElems, function(e) lines.sphere(out, round(straight(e.Center), scale), e.Radius * math.min(size[1], size[2], size[3])) end)
  each(geometry.SphylElems, function(e)
    local wide = math.max(size[1], size[2])
    lines.capsule(out, round(turned(e.Rotation, e.Center), scale), e.Radius * wide, math.max(0, (e.Length / 2 + e.Radius) * size[3] - e.Radius * wide), 3)
  end)
  each(geometry.ConvexElems, function(e)
    local points = {}
    each(e.VertexData, function(p) points[#points + 1] = { p.X, p.Y, p.Z } end)
    local transform = try(function() return e.Transform end)
    lines.hull(out, transform and placed(transform) or nil, points)
  end)
  return out
end

local function boxAround(component)   -- along the axes of the world
  local c, e = System.GetComponentBounds(component)
  local out = {}
  lines.box(out, straight(c), e.X, e.Y, e.Z)
  return out
end

local function allTriangles(sections, out)   -- of a ProceduralMeshComponent
  local count = 0
  each(sections, function(s)
    if not s.bEnableCollision then return end
    count = count + #s.ProcIndexBuffer / 3
    if count > most then error('too many') end
    local points, triangles = {}, {}
    each(s.ProcVertexBuffer, function(v) local p = v.Position points[#points + 1] = { p.X, p.Y, p.Z } end)
    each(s.ProcIndexBuffer, function(i) triangles[#triangles + 1] = i + 1 end)
    lines.mesh(out, nil, points, triangles)
  end)
  return out
end

local known = {}   -- the shapes of a mesh, by its path and the scale: reading them takes a while
local function ofMesh(mesh, scale)
  local key = ('%s %.4f %.4f %.4f'):format(System.GetPathName(mesh), scale[1], scale[2], scale[3])
  if known[key] then return known[key] end
  local setup = mesh.BodySetup
  local found = { lines = {} }
  if setup then
    simpleShapes(setup, scale, found.lines)
    local flag = setup.CollisionTraceFlag   -- 3: use complex as simple
    if flag == 3 then found.lines, found.rough = {}, true end
  end
  if found.rough then
    local ok = pcall(function()
      local low, high = mesh:GetBoundingBox().Min, mesh:GetBoundingBox().Max
      lines.box(found.lines, straight { X = (low.X + high.X) / 2, Y = (low.Y + high.Y) / 2, Z = (low.Z + high.Z) / 2 }, (high.X - low.X) / 2, (high.Y - low.Y) / 2, (high.Z - low.Z) / 2)
    end)
    if not ok then return { lines = {}, rough = true } end
  end
  known[key] = found
  return found
end

local function eye()
  local player = Statics.GetPlayerController(Lens.instances(Lens.class('Engine.World'))[1], 0)
  for _, p in ipairs(player and {} or Lens.instances(Lens.class('Engine.PlayerController'))) do if p.Player then player = p end end
  if player then return player.PlayerCameraManager:GetCameraLocation(), player end
end

-- Games often have a channel of their own for the player, and zones that notice nothing else.
local function playersChannel()
  local _, player = eye()
  local pawn = player and player.Pawn
  return pawn and pawn.RootComponent and is(pawn.RootComponent, 'Engine.PrimitiveComponent') and pawn.RootComponent:GetCollisionObjectType() or 2
end
local channels, checked = {}, -math.huge

local function kindOf(c)
  if c:GetCollisionEnabled() == 0 then return end
  if try(function() return c:IsAnySimulatingPhysics() end) then return 'loose' end
  if getTickCount() - checked > 2000 then
    channels, checked = { 0, 1, 2, 5, try(playersChannel) }, getTickCount()   -- WorldStatic, WorldDynamic, Pawn, PhysicsBody
  end
  local zone
  for _, channel in ipairs(channels) do
    local response = c:GetCollisionResponseToChannel(channel)
    if response == 2 then return 'still' end
    zone = zone or response == 1
  end
  return zone and 'zone' or nil
end

-- Each bone has shapes of its own, so the lines change with every move.
local function ofBones(c, scale)
  local asset = try(function() return c.PhysicsAssetOverride end) or try(function() return c.SkeletalMesh.PhysicsAsset end) or try(function() return c.SkinnedAsset.PhysicsAsset end)
    or try(function() return c.SkeletalMeshAsset.PhysicsAsset end)
  if not asset then return end
  local bones = {}
  each(asset.SkeletalBodySetups, function(setup) bones[#bones + 1] = { setup.BoneName, simpleShapes(setup, scale, {}) } end)
  return function()
    local out = {}
    for _, b in ipairs(bones) do
      local part = moved(b[2], placed(c:GetSocketTransform(b[1], 2)))   -- 2: along the axes of the component
      table.move(part, 1, #part, #out + 1, out)
    end
    return out
  end
end

local reader = {}
function reader.key(object) return System.GetPathName(object) end

function reader.of(actor)
  local out = {}
  each(actor:K2_GetComponentsByClass(Lens.typeof(Primitive)), function(c) out[#out + 1] = c end)
  return out
end

function reader.near(radius)
  local out, at, player = {}, eye()
  if not at then return out end
  local kinds = {}
  for i = 0, 31 do kinds[#kinds + 1] = i end
  local _, found = System.SphereOverlapComponents(player, at, radius, kinds, Lens.typeof(Primitive), {})
  each(found, function(c) out[#out + 1] = c end)
  return out
end

function reader.read(c)
  local kind = kindOf(c)
  if not kind then return {} end
  local scale, out = scaleOf(c), {}
  local function done(all, rough) return #all > 0 and { { all, on = c, kind = kind, rough = rough } } or {} end
  local function box()
    local function now() return boxAround(c) end
    return { { now(), kind = kind, rough = true, now = now } }
  end
  if is(c, 'Engine.BoxComponent') then
    local e = c.BoxExtent
    lines.box(out, nil, e.X, e.Y, e.Z)
  elseif is(c, 'Engine.SphereComponent') then
    lines.sphere(out, round(straight(), scale), c.SphereRadius * math.min(scale.size[1], scale.size[2], scale.size[3]))
  elseif is(c, 'Engine.CapsuleComponent') then
    local r = c.CapsuleRadius * math.max(scale.size[1], scale.size[2])
    lines.capsule(out, round(straight(), scale), r, math.max(0, c.CapsuleHalfHeight * scale.size[3] - r), 3)
  elseif is(c, 'Engine.SplineMeshComponent') then
    if c.BodySetup then simpleShapes(c.BodySetup, scale, out) end
  elseif is(c, 'Engine.InstancedStaticMeshComponent') then
    if not c.StaticMesh then return {} end
    local places, at = {}, eye()
    for i = 0, c:GetInstanceCount() - 1 do
      local _, t = c:GetInstanceTransform(i, true)
      local p = t.Translation
      places[#places + 1] = { t, at and (p.X - at.X) ^ 2 + (p.Y - at.Y) ^ 2 + (p.Z - at.Z) ^ 2 or i }
      if i > 3000 then break end
    end
    table.sort(places, function(a, b) return a[2] < b[2] end)
    local rough
    for i = 1, math.min(copies, #places) do
      local t = places[i][1]
      local mesh = ofMesh(c.StaticMesh, shapes.scale(t.Scale3D))
      local part = moved(mesh.lines, placed(t))
      table.move(part, 1, #part, #out + 1, out)
      rough = rough or mesh.rough
    end
    return #out > 0 and { { out, kind = kind, rough = rough } } or {}
  elseif is(c, 'Engine.StaticMeshComponent') then
    if not c.StaticMesh then return {} end
    local mesh = ofMesh(c.StaticMesh, scale)
    return done(mesh.lines, mesh.rough)
  elseif is(c, 'Engine.SkinnedMeshComponent') then
    local now = ofBones(c, scale)
    return now and { { now(), on = c, kind = kind, now = now } } or {}
  elseif is(c, 'ProceduralMeshComponent.ProceduralMeshComponent') then
    if c.bUseComplexAsSimpleCollision then
      if not pcall(allTriangles, c.ProcMeshSections, out) then return box() end
    elseif c.ProcMeshBodySetup then simpleShapes(c.ProcMeshBodySetup, scale, out) end
  elseif is(c, 'Engine.BrushComponent') then
    if c.BrushBodySetup then simpleShapes(c.BrushBodySetup, scale, out) end
  elseif System.GetObjectName(c):find('Landscape') then return {}
  else return box() end
  return done(out)
end

shapes.read = reader.read
function shapes.view() return require('collision-view')(reader) end

return shapes
