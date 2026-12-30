-- Makes simple shapes for collisions from what model-files.lua reads. Engines can only move things whose shapes have no dents.
-- local shapes = require('model-shapes')
-- shapes.hulls(model, real, thin)   a list of shapes, one for each part, or a single one if there are very many. Each is a list
--                                   of up to 64 points { x, y, z } in the axes of the game; the engine puts a skin around them.
--                                   `real` as in the options of model-files.lua; nothing is thinner than `thin`
-- shapes.capsule(model, up)         for characters: .radius, .half (of the height) and .middle, { x, y, z }. `up`: 2 or 3, which
--                                   axis points up. Arms stretched out to the sides stay outside
-- shapes.pointsOf(capsule)          the same for Unity, as a list of points like those above
-- shapes.furthest(list, thin)      up to 64 points of a flat list x, y, z, x, y, z... that make up the same shape without dents
-- shapes.outline(points)            the shape as seen along z, for 2D games: a list of { x, y }, counter-clockwise
-- shapes.body(body)                 what `body` of models.make says: its kind, and a table with weight, friction and bounce, of
--                                   which any may be nil; or nil and what is wrong

local shapes = {}
local most, enough = 16, 20000   -- shapes; points of a part to look at

-- Directions all around, of which the opposite ones count, too. The first three are the axes.
local ways = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } }
for i = 0, 28 do
  local z, angle = (i + 0.5) / 29, i * 2.399963
  local r = (1 - z * z) ^ 0.5
  ways[#ways + 1] = { r * math.cos(angle), r * math.sin(angle), z }
end

-- The points that lie furthest out in some direction. `list` has three numbers for each point.
local function furthest(list, thin)
  local count, found, out, flat, width = #list // 3, {}, {}, nil, math.huge
  for n, way in ipairs(ways) do
    local a, b, c = way[1], way[2], way[3]
    local low, high, first, last = math.huge, -math.huge, 1, 1
    for i = 1, count * 3, n > 3 and 3 * math.max(1, count // enough) or 3 do
      local d = a * list[i] + b * list[i + 1] + c * list[i + 2]
      if d < low then low, first = d, i end
      if d > high then high, last = d, i end
    end
    if high - low < width then flat, width = way, high - low end
    found[first], found[last] = true, true
  end
  local function add(i, by)
    out[#out + 1] = { list[i] + flat[1] * by, list[i + 1] + flat[2] * by, list[i + 2] + flat[3] * by }
  end
  for i = 1, count * 3, 3 do
    if found[i] and width >= thin then add(i, 0)
    elseif found[i] and #out < 64 then add(i, thin / 2) add(i, -thin / 2) end   -- engines refuse a sheet without thickness
  end
  return out
end

shapes.furthest = furthest

-- Where a node is while nothing moves: puts a point of it into the axes of the model.
local function toModel(model, index, x, y, z)
  while index do
    local node = model.nodes[index]
    local t, q, s = node.translation, node.rotation, node.scale
    x, y, z = x * s[1], y * s[2], z * s[3]
    local a, b, c, w = q[1], q[2], q[3], q[4]
    local u, v, r = 2 * (b * z - c * y), 2 * (c * x - a * z), 2 * (a * y - b * x)
    x, y, z = x + w * u + b * r - c * v + t[1], y + w * v + c * u - a * r + t[2], z + w * r + a * v - b * u + t[3]
    index = node.parent
  end
  return x, y, z
end

function shapes.hulls(model, real, thin)
  local out = {}
  for _, part in ipairs(model.parts) do
    if not part.skin then
      local list, format = {}, '<' .. (real or 'f'):rep(3)
      local step = string.packsize(format)
      for i = 1, part.count do
        local x, y, z = string.unpack(format, part.points, (i - 1) * step + 1)
        if part.node then x, y, z = toModel(model, part.node, x, y, z) end
        list[i * 3 - 2], list[i * 3 - 1], list[i * 3] = x, y, z
      end
      out[#out + 1] = furthest(list, thin)
    end
  end
  if #out <= most then return out end
  local all = {}
  for _, points in ipairs(out) do for _, p in ipairs(points) do table.move(p, 1, 3, #all + 1, all) end end
  return { furthest(all, thin) }
end

function shapes.capsule(model, up)
  local size, low = model.size, model.low
  local half = size[up] / 2
  return { up = up, half = half, radius = math.min(size[1], size[2], size[3]) / 2, middle = { low[1] + size[1] / 2, low[2] + size[2] / 2, low[3] + size[3] / 2 } }
end

function shapes.pointsOf(capsule)
  local out, m, r = {}, capsule.middle, capsule.radius
  for _, ring in ipairs { { 0.4, capsule.half }, { 1, capsule.half - r * 0.6 } } do
    for k = 0, 7 do
      local a, b = r * ring[1] * math.cos(k * math.pi / 4), r * ring[1] * math.sin(k * math.pi / 4)
      for _, side in ipairs { -1, 1 } do
        local p = { m[1] + a, m[2] + b, m[3] + side * ring[2] }
        if capsule.up == 2 then p = { m[1] + a, m[2] + side * ring[2], m[3] + b } end
        out[#out + 1] = p
      end
    end
  end
  return out
end

function shapes.outline(points)
  local sorted, out = table.move(points, 1, #points, 1, {}), {}
  table.sort(sorted, function(a, b) if a[1] ~= b[1] then return a[1] < b[1] end return a[2] < b[2] end)
  local function walk(from, to, step)
    local start = #out
    for i = from, to, step do
      local p = sorted[i]
      while #out >= start + 2 do
        local a, b = out[#out - 1], out[#out]
        if (b[1] - a[1]) * (p[2] - a[2]) - (b[2] - a[2]) * (p[1] - a[1]) > 0 then break end
        out[#out] = nil
      end
      out[#out + 1] = { p[1], p[2] }
    end
    out[#out] = nil   -- the other half begins with it
  end
  walk(1, #sorted, 1)
  walk(#sorted, 1, -1)
  return out
end

local kinds = { still = true, loose = true, none = true }
local limits = { weight = { 0.001, 1e6 }, friction = { 0, 100 }, bounce = { 0, 1 } }

function shapes.body(body)
  local given = type(body) == 'table' and body or { body }
  local kind, wants = given[1] or 'still', {}
  if not kinds[kind] then return nil, "body can be 'still', 'loose' or 'none', not " .. tostring(kind) end
  for name, value in pairs(given) do
    local limit = limits[name]
    if name ~= 1 and not limit then return nil, 'body has no ' .. tostring(name) .. ', only weight, friction and bounce' end
    if limit then
      if type(value) ~= 'number' or not (value >= limit[1] and value <= limit[2]) then
        return nil, ('%s must be a number from %g to %g, not %s'):format(name, limit[1], limit[2], tostring(value))
      end
      wants[name] = value
    end
  end
  return kind, wants
end

return shapes
