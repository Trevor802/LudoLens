-- Reads a 3D model from a GLB file, which Blender, Sketchfab and most programs that make models with AI can export:
-- local model = require('glb')(file, options); see model-files.lua, which also reads OBJ files, for both.
-- Lights, cameras and shapes that blend into each other are left out. Without options.animate, nothing moves, and a model
-- with bones gets the pose that the file has.

local readJson = require('json')
local unpack, pack = string.unpack, string.pack

local kinds = { [5120] = 'i1', [5121] = 'I1', [5122] = 'i2', [5123] = 'I2', [5125] = 'I4', [5126] = 'f' }
local most = { [5120] = 127, [5121] = 255, [5122] = 32767, [5123] = 65535, [5125] = 4294967295 }
local counts = { SCALAR = 1, VEC2 = 2, VEC3 = 3, VEC4 = 4, MAT4 = 16 }
local unreadable = { KHR_draco_mesh_compression = 'Draco', EXT_meshopt_compression = 'Meshopt', KHR_meshopt_compression = 'Meshopt' }

-- Matrices are 12 numbers: where x, y and z go, and then the origin.
local function multiply(a, b)
  local out = {}
  for c = 0, 9, 3 do
    local x, y, z = b[c + 1], b[c + 2], b[c + 3]
    for r = 1, 3 do out[c + r] = a[r] * x + a[r + 3] * y + a[r + 6] * z + (c == 9 and a[r + 9] or 0) end
  end
  return out
end

local function matrixOf(node)
  local m = node.matrix
  if m then return { m[1], m[2], m[3], m[5], m[6], m[7], m[9], m[10], m[11], m[13], m[14], m[15] } end
  local t, s = node.translation or { 0, 0, 0 }, node.scale or { 1, 1, 1 }
  local x, y, z, w = table.unpack(node.rotation or { 0, 0, 0, 1 })
  return {
    (1 - 2 * (y * y + z * z)) * s[1], 2 * (x * y + z * w) * s[1], 2 * (x * z - y * w) * s[1],
    2 * (x * y - z * w) * s[2], (1 - 2 * (x * x + z * z)) * s[2], 2 * (y * z + x * w) * s[2],
    2 * (x * z + y * w) * s[3], 2 * (y * z - x * w) * s[3], (1 - 2 * (x * x + y * y)) * s[3],
    t[1], t[2], t[3] }
end

-- The matrix for normals, which must stay at a right angle to the faces; and whether `m` makes a mirror image.
local function forNormals(m)
  local a, b, c, d, e, f, g, h, i = table.unpack(m, 1, 9)
  local out = { e * i - f * h, f * g - d * i, d * h - e * g, c * h - b * i, a * i - c * g, b * g - a * h, b * f - c * e, c * d - a * f, a * e - b * d }
  local mirror = a * out[1] + b * out[2] + c * out[3] < 0
  if mirror then for k = 1, 9 do out[k] = -out[k] end end
  return out, mirror
end

-- The other way round: the place, rotation and size that make a matrix.
local function partsOf(m)
  local s = {}
  for c = 0, 2 do s[c + 1] = (m[c * 3 + 1] ^ 2 + m[c * 3 + 2] ^ 2 + m[c * 3 + 3] ^ 2) ^ 0.5 end
  if select(2, forNormals(m)) then s[1] = -s[1] end
  local r = {}
  for k = 1, 9 do local by = s[(k - 1) // 3 + 1] r[k] = by ~= 0 and m[k] / by or 0 end
  local x, y, z, w = r[1] - r[5] - r[9], r[5] - r[1] - r[9], r[9] - r[1] - r[5], r[1] + r[5] + r[9]
  local q
  if w >= x and w >= y and w >= z then q = { r[6] - r[8], r[7] - r[3], r[2] - r[4], 1 + w }
  elseif x >= y and x >= z then q = { 1 + x, r[2] + r[4], r[7] + r[3], r[6] - r[8] }
  elseif y >= z then q = { r[2] + r[4], 1 + y, r[6] + r[8], r[7] - r[3] }
  else q = { r[7] + r[3], r[6] + r[8], 1 + z, r[2] - r[4] } end
  local long = (q[1] ^ 2 + q[2] ^ 2 + q[3] ^ 2 + q[4] ^ 2) ^ 0.5
  for k = 1, 4 do q[k] = q[k] / long end
  return { m[10], m[11], m[12] }, q, s
end

local function brightness(x) return x <= 0.0031308 and x * 12.92 or 1.055 * x ^ (1 / 2.4) - 0.055 end   -- as pictures have it

local function read(file, options)
  local f = io.open(file, 'rb') or error('cannot open ' .. file, 0)
  local data = f:read('a')
  f:close()
  if data:sub(1, 4) ~= 'glTF' or #data < 20 then error(file .. ' is not a GLB file', 0) end
  local version, _, size, kind, at = unpack('<I4I4I4c4', data, 5)
  if version ~= 2 then error('GLB files of version ' .. version .. ' are not supported', 0) end
  if kind ~= 'JSON' or at + size - 1 > #data then error(file .. ' is damaged', 0) end
  local gltf, bin = readJson(data:sub(at, at + size - 1)), nil
  at = at + size
  if at + 8 <= #data then
    size, kind, bin = unpack('<I4c4', data, at)   -- `bin`: where it starts
    if kind ~= 'BIN\0' or bin + size - 1 > #data then error(file .. ' is damaged', 0) end
  end
  for _, name in ipairs(gltf.extensionsRequired or {}) do
    if unreadable[name] then error('this file is compressed with ' .. unreadable[name] .. '; export it again without compression', 0) end
  end

  local function view(index)
    local v = gltf.bufferViews[index + 1]
    if v.buffer ~= 0 or not bin or gltf.buffers[1].uri then error('the model needs another file: ' .. tostring(gltf.buffers[v.buffer + 1].uri), 0) end
    return v, bin + (v.byteOffset or 0)
  end

  -- How to read an accessor: item i, from 0, is unpack(format, data, start + i * step), times `scale`.
  local function accessor(index, width)
    local a = gltf.accessors[index + 1]
    if a.sparse or not a.bufferView then error('the model has sparse data, which is not supported', 0) end
    if counts[a.type] ~= width then error('the model has data of a wrong kind', 0) end
    local v, start = view(a.bufferView)
    local one = '<' .. kinds[a.componentType]
    local format = '<' .. kinds[a.componentType]:rep(width)
    start = start + (a.byteOffset or 0)
    local step = v.byteStride or string.packsize(one) * width
    if a.count > 0 and start + (a.count - 1) * step + string.packsize(format) - 1 > #data then error(file .. ' is damaged', 0) end
    return { format = format, start = start, step = step, count = a.count, scale = a.normalized and 1 / most[a.componentType] or 1 }
  end

  local function material(index)
    local m = index and gltf.materials[index + 1] or {}
    local pbr = m.pbrMetallicRoughness or {}
    local old = m.extensions and m.extensions.KHR_materials_pbrSpecularGlossiness or {}
    local out = { name = m.name or 'material ' .. (index or 'none'), uv = 'TEXCOORD_0' }
    -- All pictures share the places on them that the first one has, as the mesh keeps only one for each point.
    local function picture(info, what)
      if not info then return end
      local move = info.extensions and info.extensions.KHR_texture_transform
      local uv = 'TEXCOORD_' .. (move and move.texCoord or info.texCoord or 0)
      local function same(a, b)
        for _, key in ipairs { 'offset', 'scale' } do
          local p, q, usual = a and a[key], b and b[key], key == 'scale' and 1 or 0
          for i = 1, 2 do if (p and p[i] or usual) ~= (q and q[i] or usual) then return false end end
        end
        return (a and a.rotation or 0) == (b and b.rotation or 0)
      end
      if not out.placed then out.uv, out.move, out.placed = uv, move, true
      elseif uv ~= out.uv or not same(move, out.move) then return print(('%s: %s is left out, as it lies on the model in another way'):format(out.name, what)) end
      local source = gltf.textures[info.index + 1].source
      local image = source and gltf.images[source + 1]
      local bytes
      if image and image.bufferView then
        local v, start = view(image.bufferView)
        bytes = data:sub(start, start + v.byteLength - 1)
      end
      if bytes and (bytes:sub(1, 4) == '\x89PNG' or bytes:sub(1, 2) == '\xFF\xD8') then return bytes end
      print(('%s: %s is not a PNG or JPG inside the file'):format(out.name, what))
    end
    out.image = picture(pbr.baseColorTexture or old.diffuseTexture, 'its picture')
    out.bumps = picture(m.normalTexture, 'its normal map')   -- green is up
    out.bumpy = m.normalTexture and m.normalTexture.scale or 1
    out.surface = picture(pbr.metallicRoughnessTexture, 'its metal and roughness map')   -- green: rough, blue: metal
    out.glow = picture(m.emissiveTexture, 'the picture of its light')
    local light, strong = m.emissiveFactor or { 0, 0, 0 }, m.extensions and m.extensions.KHR_materials_emissive_strength
    strong = m.emissiveTexture and not out.glow and 0 or strong and strong.emissiveStrength or 1   -- else all of it would shine
    out.light = { light[1] * strong, light[2] * strong, light[3] * strong }
    out.shade = picture(m.occlusionTexture, 'its map of dark corners')   -- red
    out.shady = m.occlusionTexture and m.occlusionTexture.strength or 1
    local c = pbr.baseColorFactor or old.diffuseFactor or { 1, 1, 1, 1 }
    out.linear = { c[1], c[2], c[3] }
    out.metal = (not m.pbrMetallicRoughness or pbr.metallicRoughnessTexture and not out.surface) and 0 or pbr.metallicFactor or 1
    out.rough = pbr.roughnessFactor or 1
    out.alpha, out.see, out.cutoff, out.double = c[4] or 1, m.alphaMode, m.alphaCutoff or 0.5, m.doubleSided   -- see: 'MASK', 'BLEND' or not at all
    out.colour = { brightness(c[1]), brightness(c[2]), brightness(c[3]) }
    return out
  end

  local real = options.real or 'f'
  local three, two, whole = '<' .. real:rep(3), '<' .. real:rep(2), '<i4i4i4'
  local wide, flat = string.packsize(three), string.packsize(two)
  local model, materials, open = { parts = {} }, {}, {}
  local lowX, lowY, lowZ, highX, highY, highZ = math.huge, math.huge, math.huge, -math.huge, -math.huge, -math.huge

  -- The corners of the triangles, from 0, as one list.
  local function corners(primitive, count)
    local list, mode = {}, primitive.mode or 4
    if primitive.indices then
      local a = accessor(primitive.indices, 1)
      if a.step == string.packsize(a.format) then   -- many at once
        for i = 0, a.count - 1, 200 do
          local n = math.min(200, a.count - i)
          table.move({ unpack('<' .. a.format:sub(2):rep(n), data, a.start + i * a.step) }, 1, n, i + 1, list)
        end
      else for i = 0, a.count - 1 do list[i + 1] = unpack(a.format, data, a.start + i * a.step) end end
    else for i = 1, count do list[i] = i - 1 end end
    if mode == 4 then
      for i = #list, #list - #list % 3 + 1, -1 do list[i] = nil end
      return list
    end
    local out = {}
    for i = 3, #list do
      local n = #out
      if mode == 6 then out[n + 1], out[n + 2], out[n + 3] = list[1], list[i - 1], list[i]
      elseif i % 2 == 1 then out[n + 1], out[n + 2], out[n + 3] = list[i - 2], list[i - 1], list[i]
      else out[n + 1], out[n + 2], out[n + 3] = list[i - 1], list[i - 2], list[i] end
    end
    return out
  end

  -- Normals for a mesh without them: the average of the faces at each point.
  local function smooth(places, list, count)
    local sums = {}
    for i = 1, count * 3 do sums[i] = 0 end
    for k = 1, #list, 3 do
      local i, j, l = list[k] * 3, list[k + 1] * 3, list[k + 2] * 3
      local x, y, z = places[i + 1], places[i + 2], places[i + 3]
      local x1, y1, z1, x2, y2, z2 = places[j + 1] - x, places[j + 2] - y, places[j + 3] - z, places[l + 1] - x, places[l + 2] - y, places[l + 3] - z
      x, y, z = y1 * z2 - z1 * y2, z1 * x2 - x1 * z2, x1 * y2 - y1 * x2
      sums[i + 1], sums[i + 2], sums[i + 3] = sums[i + 1] + x, sums[i + 2] + y, sums[i + 3] + z
      sums[j + 1], sums[j + 2], sums[j + 3] = sums[j + 1] + x, sums[j + 2] + y, sums[j + 3] + z
      sums[l + 1], sums[l + 2], sums[l + 3] = sums[l + 1] + x, sums[l + 2] + y, sums[l + 3] + z
    end
    return sums
  end

  local function newPart(m, to)
    local part = { node = to.node, skin = to.skin, bones = to.skin and {}, name = m.name, key = m, look = m, colour = m.colour, linear = m.linear, image = m.image, count = 0, points = {}, normals = {}, uvs = {}, triangles = {} }
    model.parts[#model.parts + 1] = part
    to[m] = part
    return part
  end

  -- Whether any point of a list is at another place than x y.
  local function spread(a, x, y)
    for v = 0, a.count - 1 do
      local s, t = unpack(a.format, data, a.start + v * a.step)
      if s ~= x or t ~= y then return true end
    end
    return false
  end

  -- The places on the pictures. Some converters leave the list that the material asks for empty, with every point at 0 0, and
  -- put the real one after it. One place for all points is right for a part of a single colour, but hardly in that corner.
  local function placesOf(has, m)
    local uv = has[m.uv] and accessor(has[m.uv], 2)
    if not uv or not m.placed or m.move or spread(uv, 0, 0) then return uv end
    for n = 0, 7 do
      local name = 'TEXCOORD_' .. n
      local other = name ~= m.uv and has[name] and accessor(has[name], 2)
      if other and other.count > 0 and spread(other, unpack(other.format, data, other.start)) then
        if not m.told then print(('%s: every point has the same place on its pictures (%s), which looks like a mistake in the file; %s is used'):format(m.name, m.uv, name)) end
        m.told = true
        return other
      end
    end
    return uv
  end

  -- `to`: what the points belong to, with the part for each material; `place`: where that is, if not at the origin.
  local function add(primitive, matrix, joints, to, place)
    local mode = primitive.mode or 4
    if mode < 4 then return end   -- points and lines
    if primitive.extensions then
      for name in pairs(primitive.extensions) do
        if unreadable[name] then error('this file is compressed with ' .. unreadable[name] .. '; export it again without compression', 0) end
      end
    end
    local has = primitive.attributes
    if not has.POSITION then return end
    local index = primitive.material or -1
    local m = materials[index] or material(primitive.material)
    materials[index] = m
    local position = accessor(has.POSITION, 3)
    local count = position.count
    local list = corners(primitive, count)
    for i = 1, #list do
      if list[i] >= count then error('a face uses a point that is not there', 0) end
    end
    local normal, uv = has.NORMAL and accessor(has.NORMAL, 3), placesOf(has, m)
    local joint, weight
    if joints and has.JOINTS_0 and has.WEIGHTS_0 then joint, weight = accessor(has.JOINTS_0, 4), accessor(has.WEIGHTS_0, 4) end

    -- Every point goes to its place; the lists have three numbers for each.
    local places, directions = {}, not normal and {} or nil
    local points, normals, uvs, bones = {}, {}, {}, to.skin and {}
    local cross, mirror = forNormals(matrix)
    local a, b, c, d, e, f, g, h, i, tx, ty, tz = table.unpack(matrix)
    local na, nb, nc, nd, ne, nf, ng, nh, ni = table.unpack(cross)
    local huge = math.huge
    if not normal then   -- first where the points are, as the normals depend on them
      for v = 0, count - 1 do places[v * 3 + 1], places[v * 3 + 2], places[v * 3 + 3] = unpack(position.format, data, position.start + v * position.step) end
      directions = smooth(places, list, count)
    end
    for v = 0, count - 1 do
      local x, y, z = unpack(position.format, data, position.start + v * position.step)
      if position.scale ~= 1 then x, y, z = x * position.scale, y * position.scale, z * position.scale end
      local nx, ny, nz
      if normal then nx, ny, nz = unpack(normal.format, data, normal.start + v * normal.step)
      else nx, ny, nz = directions[v * 3 + 1], directions[v * 3 + 2], directions[v * 3 + 3] end
      if joint then
        local j = { unpack(joint.format, data, joint.start + v * joint.step) }
        local w = { unpack(weight.format, data, weight.start + v * weight.step) }
        local sum = w[1] + w[2] + w[3] + w[4]
        if bones then   -- the strongest first
          local order = { 1, 2, 3, 4 }
          table.sort(order, function(l, r) if w[l] ~= w[r] then return w[l] > w[r] end return l < r end)
          local by = sum > 0 and 1 / sum or 0
          local o, q, r, s = table.unpack(order)
          bones[v + 1] = pack('<ffffi4i4i4i4', sum > 0 and w[o] * by or 1, w[q] * by, w[r] * by, w[s] * by, j[o], j[q], j[r], j[s])
        end
        local mixed = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }
        for k = 1, 4 do
          local bone = w[k] ~= 0 and joints[j[k] + 1]
          if bone then for n = 1, 12 do mixed[n] = mixed[n] + bone[n] * w[k] / sum end end
        end
        if bones then place = mixed
        else
          a, b, c, d, e, f, g, h, i, tx, ty, tz = table.unpack(mixed)
          cross, mirror = forNormals(mixed)
          na, nb, nc, nd, ne, nf, ng, nh, ni = table.unpack(cross)
        end
      end
      if bones and not joint then bones[v + 1] = pack('<ffffi4i4i4i4', 1, 0, 0, 0, 0, 0, 0, 0) end
      local px, py, pz = x, y, z
      x, y, z = a * x + d * y + g * z + tx, b * x + e * y + h * z + ty, c * x + f * y + i * z + tz
      nx, ny, nz = na * nx + nd * ny + ng * nz, nb * nx + ne * ny + nh * nz, nc * nx + nf * ny + ni * nz
      local long = (nx * nx + ny * ny + nz * nz) ^ 0.5
      if long > 0 then nx, ny, nz = nx / long, ny / long, nz / long else nx, ny, nz = 0, 0, 1 end
      points[v + 1], normals[v + 1] = pack(three, x, y, z), pack(three, nx, ny, nz)
      if place then
        local p = place
        x, y, z = p[1] * px + p[4] * py + p[7] * pz + p[10], p[2] * px + p[5] * py + p[8] * pz + p[11], p[3] * px + p[6] * py + p[9] * pz + p[12]
      end
      if x < lowX then lowX = x end
      if y < lowY then lowY = y end
      if z < lowZ then lowZ = z end
      if x > highX then highX = x end
      if y > highY then highY = y end
      if z > highZ then highZ = z end
      local s, t = 0, 0
      if uv then
        s, t = unpack(uv.format, data, uv.start + v * uv.step)
        s, t = s * uv.scale, t * uv.scale
        if m.move then
          local size, by, turn = m.move.scale or { 1, 1 }, m.move.offset or { 0, 0 }, m.move.rotation or 0
          s, t = s * size[1], t * size[2]
          s, t = math.cos(turn) * s + math.sin(turn) * t + by[1], math.cos(turn) * t - math.sin(turn) * s + by[2]
        end
      end
      uvs[v + 1] = pack(two, s, options.uvFromTop and t or 1 - t)
    end

    -- `matrix` includes the axes of the game, which may be a mirror image themselves; options.flip is about those.
    local flip = (options.flip or false) ~= (mirror ~= model.mirror)
    local limit = options.most or math.huge
    local part = to[m] or newPart(m, to)
    local seen, k = {}, 1
    while k <= #list do
      if part.count + 3 > limit then part, seen = newPart(m, to), {} end
      local at, to, triangles = part.count, limit - 3, part.triangles
      local allPoints, allNormals, allUvs, first = part.points, part.normals, part.uvs, at
      while k <= #list and at <= to do
        local p, q, r = list[k], list[k + 1], list[k + 2]
        local x, y, z = seen[p], seen[q], seen[r]
        if not x then x, at = at, at + 1; seen[p] = x; allPoints[at], allNormals[at], allUvs[at] = points[p + 1], normals[p + 1], uvs[p + 1] end
        if not y then y = seen[q] end
        if not y then y, at = at, at + 1; seen[q] = y; allPoints[at], allNormals[at], allUvs[at] = points[q + 1], normals[q + 1], uvs[q + 1] end
        if not z then z = seen[r] end
        if not z then z, at = at, at + 1; seen[r] = z; allPoints[at], allNormals[at], allUvs[at] = points[r + 1], normals[r + 1], uvs[r + 1] end
        triangles[#triangles + 1] = flip and pack(whole, x, z, y) or pack(whole, x, y, z)
        k = k + 3
      end
      if bones then for old, new in pairs(seen) do if new >= first then part.bones[new + 1] = bones[old + 1] end end end
      part.count = at
    end
  end

  -- The axes of the game come first, so that every point is worked out only once.
  local axes = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }
  for n, unit in ipairs { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } do table.move(options.convert(table.unpack(unit)), 1, 3, n * 3 - 2, axes) end
  model.mirror = select(2, forNormals(axes))

  local nodes, places, inside = gltf.nodes or {}, {}, {}
  for i, node in ipairs(nodes) do for _, child in ipairs(node.children or {}) do inside[child] = i - 1 end end

  -- What moves. The axes of the game are those of the file in another order or direction, so numbers only change places.
  local unit = (axes[1] ^ 2 + axes[2] ^ 2 + axes[3] ^ 2) ^ 0.5
  local function along(x, y, z)
    return axes[1] * x + axes[4] * y + axes[7] * z, axes[2] * x + axes[5] * y + axes[8] * z, axes[3] * x + axes[6] * y + axes[9] * z
  end
  local turned = {
    translation = along,
    scale = function(x, y, z)
      local function size(k) return (math.abs(axes[k]) * x + math.abs(axes[k + 3]) * y + math.abs(axes[k + 6]) * z) / unit end
      return size(1), size(2), size(3)
    end,
    rotation = function(x, y, z, w)
      local by = (model.mirror and -1 or 1) / unit
      x, y, z = along(x, y, z)
      return x * by, y * by, z * by, w
    end,
  }
  local function pose(node)
    local t, r, s = node.translation or { 0, 0, 0 }, node.rotation or { 0, 0, 0, 1 }, node.scale or { 1, 1, 1 }
    if node.matrix then t, r, s = partsOf(matrixOf(node)) end
    return { translation = { turned.translation(table.unpack(t)) }, rotation = { turned.rotation(table.unpack(r)) }, scale = { turned.scale(table.unpack(s)) } }
  end

  local function same(a, at, b)   -- a rotation and its opposite are the same
    local sign = #b == 4 and a[at + 1] * b[1] + a[at + 2] * b[2] + a[at + 3] * b[3] + a[at + 4] * b[4] < 0 and -1 or 1
    local size = 1e-6
    for k = 1, #b do size = math.max(size, math.abs(b[k]) * 1e-5) end
    for k = 1, #b do if math.abs(a[at + k] * sign - b[k]) > size * (#b == 4 and 10 or 1) then return false end end
    return true
  end

  local function readAnimation(animation, number)
    local out = { name = animation.name or 'animation ' .. number, duration = 0, fixed = {}, channels = {} }
    local times = {}
    for _, channel in ipairs(animation.channels) do
      local index, kind = channel.target.node, channel.target.path
      local sampler = animation.samplers[channel.sampler + 1]
      if index and turned[kind] and not nodes[index + 1].matrix then
        if not times[sampler.input] then
          local a, list = accessor(sampler.input, 1), {}
          for k = 0, a.count - 1 do list[k + 1] = unpack(a.format, data, a.start + k * a.step) end
          times[sampler.input] = list
          out.duration = math.max(out.duration, list[#list] or 0)
        end
        local width = kind == 'rotation' and 4 or 3
        local a, values, how = accessor(sampler.output, width), {}, sampler.interpolation or 'LINEAR'
        local turn, by = turned[kind], a.scale
        for k = 0, a.count - 1 do
          local x, y, z, w = unpack(a.format, data, a.start + k * a.step)
          values[k * width + 1], values[k * width + 2], values[k * width + 3], x = turn(x * by, y * by, z * by, width == 4 and w * by or nil)
          if width == 4 then values[k * width + 4] = x end
        end
        local keys, each = #times[sampler.input], how == 'CUBICSPLINE' and 3 or 1
        if keys == 0 or a.count < keys * each then error('an animation in the file is damaged', 0) end
        local start = each == 3 and width or 0   -- a curve has a tangent before and after each value
        local first, constant = table.move(values, start + 1, start + width, 1, {}), true
        for k = 0, keys - 1 do
          if not same(values, k * each * width + start, first) then constant = false break end
          if each == 3 then
            for n = 1, width do if values[k * 3 * width + n] ~= 0 or values[k * 3 * width + 2 * width + n] ~= 0 then constant = false end end
          end
        end
        local rest = pose(nodes[index + 1])[kind]
        if not constant or not same(first, 0, rest) then
          out.channels[#out.channels + 1] = { node = index, kind = kind, width = width, how = how, times = times[sampler.input], values = values, constant = constant and first or nil }
        end
      end
    end
    return out
  end

  -- `kept`: the objects of the file that move or carry others that do; from the index in the file to that in model.nodes.
  local kept, live, animations = {}, {}, {}
  local function keep(index) while index and not kept[index] do kept[index], index = true, inside[index] end end
  if options.animate and gltf.animations then
    local moves, used = {}, {}
    for n, animation in ipairs(gltf.animations) do
      animations[n] = readAnimation(animation, n)
      for _, channel in ipairs(animations[n].channels) do moves[channel.node] = true end
    end
    local function moving(index) while index do if moves[index] then return true end index = inside[index] end return false end
    local function use(index) while index and not used[index] do used[index], index = true, inside[index] end end
    for i, node in ipairs(nodes) do
      if node.mesh and not node.skin then use(i - 1)
      elseif node.mesh and live[node.skin] == nil then
        local joints, any = gltf.skins[node.skin + 1].joints, false
        for _, joint in ipairs(joints) do any = any or moving(joint) end
        live[node.skin] = any and options.animate == 'bones'
        if live[node.skin] then for _, joint in ipairs(joints) do use(joint) keep(joint) end
        elseif any then   -- then what the bones carry must not move either
          model.stiff = true
          for _, joint in ipairs(joints) do
            local index = joint
            while index do moves[index], index = nil, inside[index] end
          end
        end
      end
    end
    for index in pairs(moves) do if used[index] then keep(index) end end
  end

  -- `places` is where an object is in the model, `near` where it is as seen from the closest one that is kept.
  local near, owner = {}, {}
  local function place(index, above, from, by, depth)
    if depth > 1000 then error('the objects in the file contain each other', 0) end
    local node = nodes[index + 1]
    local matrix = matrixOf(node)
    places[index] = multiply(above, matrix)
    if kept[index] then
      model.nodes = model.nodes or {}
      local own = pose(node)
      own.name, own.parent = node.name or 'object', by
      model.nodes[#model.nodes + 1] = own
      kept[index], by, from = #model.nodes, #model.nodes, axes
    else from = multiply(from, matrix) end
    near[index], owner[index] = from, by
    for _, child in ipairs(node.children or {}) do place(child, places[index], from, by, depth + 1) end
  end
  local scene = gltf.scenes and gltf.scenes[(gltf.scene or 0) + 1]
  local shown = {}
  if scene then shown = scene.nodes or {}
  else for i = 0, #nodes - 1 do if not inside[i] then shown[#shown + 1] = i end end end
  for _, i in ipairs(shown) do place(i, axes, axes, nil, 0) end
  for i = 0, #nodes - 1 do
    local node = nodes[i + 1]
    if places[i] and node.mesh then
      local joints, matrix, to
      if node.skin then
        local skin = gltf.skins[node.skin + 1]
        local start = skin.inverseBindMatrices and accessor(skin.inverseBindMatrices, 16)
        joints = {}
        for n, joint in ipairs(skin.joints) do
          joints[n] = places[joint] or axes
          if start then joints[n] = multiply(joints[n], matrixOf { matrix = { unpack(start.format, data, start.start + (n - 1) * start.step) } }) end
        end
        if live[node.skin] then
          to = open['skin ' .. node.skin]
          if not to then
            to = { skin = { nodes = {}, binds = {} } }
            open['skin ' .. node.skin] = to
            for n, joint in ipairs(skin.joints) do
              if not places[joint] then error('a bone is not in the scene', 0) end
              -- From the axes of the game to those of the file, then into the bone, and back again.
              local bind = start and matrixOf { matrix = { unpack(start.format, data, start.start + (n - 1) * start.step) } } or { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 }
              local back = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }
              for r = 0, 2 do for c = 0, 2 do back[c * 3 + r + 1] = axes[r * 3 + c + 1] / unit ^ 2 end end
              local m = multiply(multiply(axes, bind), back)
              to.skin.nodes[n] = kept[joint]
              to.skin.binds[n] = pack('<ffffffffffffffff', m[1], m[2], m[3], 0, m[4], m[5], m[6], 0, m[7], m[8], m[9], 0, m[10], m[11], m[12], 1)
            end
            to.skin.binds = table.concat(to.skin.binds)
          end
          matrix = axes
        end
      end
      if not to then   -- objects that do not move by themselves become one
        local by = not node.skin and owner[i] or 0
        to = open[by] or { node = by > 0 and by or nil }
        open[by], matrix = to, by > 0 and near[i] or places[i]
      end
      for _, primitive in ipairs(gltf.meshes[node.mesh + 1].primitives) do add(primitive, matrix, joints, to, to.node and places[i]) end
    end
  end

  local parts = {}
  for _, part in ipairs(model.parts) do
    if #part.triangles > 0 then
      for _, name in ipairs { 'points', 'normals', 'uvs', 'triangles', 'bones' } do part[name] = part[name] and table.concat(part[name]) end
      parts[#parts + 1] = part
    end
  end
  if #parts == 0 then error('there are no faces in ' .. file, 0) end
  model.parts, model.size, model.low, model.animations = parts, { highX - lowX, highY - lowY, highZ - lowZ }, { lowX, lowY, lowZ }, {}
  for _, animation in ipairs(animations) do
    local channels = {}
    for _, channel in ipairs(animation.channels) do
      channel.node = kept[channel.node]
      if type(channel.node) ~= 'number' then   -- does not move anything that can be seen
      elseif channel.constant then
        animation.fixed[channel.node] = animation.fixed[channel.node] or {}
        animation.fixed[channel.node][channel.kind] = channel.constant
      else channels[#channels + 1] = channel end
    end
    animation.channels = channels
    if #channels > 0 or next(animation.fixed) then model.animations[#model.animations + 1] = animation end
  end
  return model
end

return function(file, options)
  local ok, result = pcall(read, file, options)
  if ok then return result end
  return nil, result
end
