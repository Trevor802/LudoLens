-- Turns simple shapes into lines for Lens.draw: six numbers for each, from x, y, z, to x, y, z.
-- local lines = require('shape-lines')
-- All of these add to the list `out`. `put` takes the x, y, z of the shape and returns those to draw, for example moved or
-- turned; nil: as they are.
-- lines.box(out, put, x, y, z)                  from -x, -y, -z to x, y, z
-- lines.sphere(out, put, radius)
-- lines.capsule(out, put, radius, half, axis)   `half`: how far the middles of its two ends are from its own; axis 1, 2 or 3
-- lines.arc(out, put, radius, a, b, from, to)   around in the plane of the axes a and b, in quarters of a circle
-- lines.path(out, put, points, closed)          a list of { x, y, z }; z may be left out
-- lines.hull(out, put, points)                  the skin around a list of { x, y, z }. False if they are all in one plane
-- lines.mesh(out, put, points, triangles)       `triangles`: numbers of points from 1 on, three for each. Edges between
--                                               triangles that lie in one plane are left out

local lines = {}

local function same(x, y, z) return x, y, z end

local function add(out, put, x1, y1, z1, x2, y2, z2)
  local n = #out
  out[n + 1], out[n + 2], out[n + 3] = put(x1, y1, z1)
  out[n + 4], out[n + 5], out[n + 6] = put(x2, y2, z2)
end

function lines.box(out, put, x, y, z)
  put = put or same
  for _, a in ipairs { -1, 1 } do for _, b in ipairs { -1, 1 } do
    add(out, put, -x, a * y, b * z, x, a * y, b * z)
    add(out, put, a * x, -y, b * z, a * x, y, b * z)
    add(out, put, a * x, b * y, -z, a * x, b * y, z)
  end end
end

function lines.arc(out, put, radius, a, b, from, to, shift, axis)
  put = put or same
  local steps, last = math.ceil((to - from) * 6), nil
  for i = 0, steps do
    local angle, p = (from + (to - from) * i / steps) * math.pi / 2, { 0, 0, 0 }
    p[a], p[b] = radius * math.cos(angle), radius * math.sin(angle)
    if shift then p[axis] = p[axis] + shift end
    if last then add(out, put, last[1], last[2], last[3], p[1], p[2], p[3]) end
    last = p
  end
end

function lines.sphere(out, put, radius)
  lines.arc(out, put, radius, 1, 2, 0, 4)
  lines.arc(out, put, radius, 2, 3, 0, 4)
  lines.arc(out, put, radius, 3, 1, 0, 4)
end

function lines.capsule(out, put, radius, half, axis)
  put = put or same
  local a, b = axis % 3 + 1, (axis + 1) % 3 + 1
  for _, side in ipairs { -1, 1 } do
    lines.arc(out, put, radius, a, b, 0, 4, side * half, axis)
    for _, across in ipairs { a, b } do
      lines.arc(out, put, radius, across, axis, side < 0 and 2 or 0, side < 0 and 4 or 2, side * half, axis)
      local p, q = { 0, 0, 0 }, { 0, 0, 0 }
      p[across], q[across], p[axis], q[axis] = side * radius, side * radius, -half, half
      add(out, put, p[1], p[2], p[3], q[1], q[2], q[3])
    end
  end
end

function lines.path(out, put, points, closed)
  put = put or same
  for i = closed and 1 or 2, #points do
    local p, q = points[i > 1 and i - 1 or #points], points[i]
    add(out, put, p[1], p[2], p[3] or 0, q[1], q[2], q[3] or 0)
  end
end

local function minus(p, q) return p[1] - q[1], p[2] - q[2], p[3] - q[3] end
local function cross(a, b, c, x, y, z) return b * z - c * y, c * x - a * z, a * y - b * x end

-- The plane of a triangle: a direction of length 1 and how far it is along that. Nil if it has no area.
local function plane(p, q, r)
  local a, b, c = minus(q, p)
  local d, e, f = minus(r, p)
  local x, y, z = cross(a, b, c, d, e, f)
  local n = (x * x + y * y + z * z) ^ 0.5
  if not (n > 1e-12) or n < 1e-9 * (a * a + b * b + c * c + d * d + e * e + f * f) then return end
  x, y, z = x / n, y / n, z / n
  return x, y, z, x * p[1] + y * p[2] + z * p[3]
end

function lines.mesh(out, put, points, triangles)
  put = put or same
  local at, first = {}, {}   -- points in the same place count as one: meshes have several where the light changes
  for i, p in ipairs(points) do
    local key = ('%.5g %.5g %.5g'):format(p[1] + 0.0, p[2] + 0.0, p[3] + 0.0)
    at[key] = at[key] or i
    first[i] = at[key]
  end
  local edges, order = {}, {}
  for i = 1, #triangles - 2, 3 do
    local a, b, c = first[triangles[i]], first[triangles[i + 1]], first[triangles[i + 2]]
    if a and b and c then
      local x, y, z = plane(points[a], points[b], points[c])
      if x then
        for _, e in ipairs { { a, b }, { b, c }, { c, a } } do
          local low, high = math.min(e[1], e[2]), math.max(e[1], e[2])
          local key = low * 0x1000000 + high
          local edge = edges[key]
          if not edge then
            edge = { low, high, x, y, z }
            edges[key], order[#order + 1] = edge, edge
          elseif math.abs(edge[3] * x + edge[4] * y + edge[5] * z) > 0.999 then edge.flat = edge.flat == nil
          else edge.flat = false end
        end
      end
    end
  end
  for _, e in ipairs(order) do
    local p, q = points[e[1]], points[e[2]]
    if not e.flat then add(out, put, p[1], p[2], p[3], q[1], q[2], q[3]) end
  end
end

-- Begins with four points and takes in one after the other: the faces it sees go, and new ones close the hole.
function lines.hull(out, put, points)
  if #points < 4 then return false end
  local low, high = { math.huge, math.huge, math.huge }, { -math.huge, -math.huge, -math.huge }
  for _, p in ipairs(points) do for k = 1, 3 do low[k], high[k] = math.min(low[k], p[k]), math.max(high[k], p[k]) end end
  local size = math.max(high[1] - low[1], high[2] - low[2], high[3] - low[3])
  local little = size * 1e-5
  local function furthest(measure)
    local best, most = nil, little
    for i, p in ipairs(points) do local d = measure(p) if d > most then best, most = i, d end end
    return best
  end
  local one = points[1]
  local b = furthest(function(p) local x, y, z = minus(p, one) return (x * x + y * y + z * z) ^ 0.5 end)
  if not b then return false end
  local ax, ay, az = minus(points[b], one)
  local long = (ax * ax + ay * ay + az * az) ^ 0.5
  local c = furthest(function(p) local x, y, z = minus(p, one) x, y, z = cross(ax, ay, az, x, y, z) return (x * x + y * y + z * z) ^ 0.5 / long end)
  if not c then return false end
  local nx, ny, nz, far = plane(one, points[b], points[c])
  local d = nx and furthest(function(p) return math.abs(nx * p[1] + ny * p[2] + nz * p[3] - far) end)
  if not d then return false end

  local middle = {}
  for k = 1, 3 do middle[k] = (one[k] + points[b][k] + points[c][k] + points[d][k]) / 4 end
  local faces = {}
  local function face(i, j, k)
    local x, y, z, w = plane(points[i], points[j], points[k])
    if not x then return end
    if x * middle[1] + y * middle[2] + z * middle[3] > w then i, j, x, y, z, w = j, i, -x, -y, -z, -w end
    faces[#faces + 1] = { i, j, k, x, y, z, w }
  end
  face(1, b, c) face(1, b, d) face(1, c, d) face(b, c, d)
  for i, p in ipairs(points) do
    local seen, kept = {}, {}
    for _, f in ipairs(faces) do
      if f[4] * p[1] + f[5] * p[2] + f[6] * p[3] - f[7] > little then seen[#seen + 1] = f else kept[#kept + 1] = f end
    end
    if #seen > 0 then
      local border = {}
      for _, f in ipairs(seen) do for _, e in ipairs { { f[1], f[2] }, { f[2], f[3] }, { f[3], f[1] } } do
        local back = e[2] * 0x100000 + e[1]
        if border[back] then border[back] = nil else border[e[1] * 0x100000 + e[2]] = e end
      end end
      faces = kept
      for _, e in pairs(border) do face(e[1], e[2], i) end
    end
  end
  local triangles = {}
  for _, f in ipairs(faces) do table.move(f, 1, 3, #triangles + 1, triangles) end
  lines.mesh(out, put, points, triangles)
  return true
end

return lines
