-- local characters = require('unreal-characters'): turns models with bones into files that the engine loads like its own.
-- characters.supported() returns the version of the engine if this can write its files, or nil and the reason.
-- characters.make(file, model, at, size, turn, near) returns an actor, its component, and what plays the animations. `model`
-- comes from model-files.lua with characters.options; the other arguments are those of unreal-paks.lua.
--
-- The files go into a pak in the folder for temporary files, or into containers if the game has those (unreal-iostore.lua): a skeleton, a mesh, and one more for each animation. Nothing in
-- them is taken from the game. The next time, a pak of the same model is used again. The engine moves the bones itself.
--
-- characters.shows(component, material) returns the texture of a material that shows other pictures, and characters.shown(component)
-- finds such a material and its texture, both by trying (unreal-shows.lua). characters.suits and characters.material judge by
-- names, for games where one cannot try.
-- characters.copy(component, slot, material) gives it a copy that can be changed without changing the game's.
--
-- Bones keep their names, but only with letters, digits, '_', '-' and spaces; the others become '_'.

local paks, containers = require('unreal-paks'), require('unreal-iostore')
local animate, colourTexture, shows = require('model-animation'), require('unreal-textures'), require('unreal-shows')
local System = Lens.class('Engine.KismetSystemLibrary')
local pack, unpack, rep, floor = string.pack, string.unpack, string.rep, math.floor
local characters = {}

local revision = 3      -- higher whenever the files get different, so that old ones are not used any more
local rate = 30         -- frames per second of the animations; the engine blends between them
local tag = '\xC1\x83\x2A\x9E'
-- A mistake can crash the game: add a version only after trying it in one.
local tested = {
  pak        = { ['4.26'] = true, ['4.27'] = true, ['5.3'] = true },
  containers = { ['5.4'] = true },
}

-- What differs between the versions of the engine: the first version that has it, and the first one that does not any more.
-- Nothing below asks for a version, only for these. A new version needs its changes here, and a test in a game.
local changes = {
  -- the head of a file, and its lists of imports and exports
  numbered        = { '5.0' },          -- properties are stored in the order of the class, not with their names
  secondVersion   = { '5.0' },          -- a number for versions of Unreal 5
  namesInData     = { '5.0' },          -- how many names the contents use, and where large data is
  optional        = { '5.0' },          -- imports and exports that may be missing
  exportId        = { '4.0', '5.1' },   -- 16 bytes for each export
  inherited       = { '5.1' },
  ownName         = { '5.1' },          -- the file knows its own path
  softPaths       = { '5.1' },
  dataList        = { '5.2' },
  -- all contents
  doubles         = { '5.0' },          -- places and turns have 8 bytes for each number
  overrides       = { '5.4', '5.5' },   -- which properties differ from the object it was made from; later only in the editor
  -- the skeleton
  curveNames      = { '4.0', '5.3' },   -- since then in an object of its own
  -- the mesh
  twins           = { '4.0', '5.0' },   -- lists of points at the same place; later marked as left out
  seenByRays      = { '5.0' },
  edges           = { '4.0', '5.0' },   -- triangles with their neighbours
  wideWeights     = { '5.2' },          -- whether weights have 16 bits
  rayTracing      = { '4.27' },
  packedMorphs    = { '5.0' },
  pointAttributes = { '5.3' },
  halfEdges       = { '5.4' },          -- marked as left out
}

-- Where the properties are in their class, with those of the classes it comes from after its own.
local places = {
  ['5.3'] = {
    Skeleton = { BoneTree = 0, AssetUserData = 8 },
    SkeletalMesh = { Skeleton = 0, LODInfo = 6 },
    AnimSequence = { BoneCompressionSettings = 0, CurveCompressionSettings = 1, VariableFrameStrippingSettings = 2, TargetFrameRate = 16,
      PlatformTargetFrameRate = 17, SequenceLength = 20, RateScale = 22, Skeleton = 24 },
  },
  ['5.4'] = {
    Skeleton = { BoneTree = 0, AssetUserData = 8 },
    SkeletalMesh = { Skeleton = 0, LODInfo = 6 },
    AnimSequence = { BoneCompressionSettings = 0, CurveCompressionSettings = 1, VariableFrameStrippingSettings = 2, TargetFrameRate = 17,
      PlatformTargetFrameRate = 18, SequenceLength = 21, RateScale = 23, Skeleton = 25 },
  },
}

local function versionNumber(version)
  local major, minor = version:match('^(%d+)%.(%d+)$')
  return major * 1000 + minor
end

local function formatOf(version)
  local now, format = versionNumber(version), { places = places[version] }
  for name, c in pairs(changes) do format[name] = now >= versionNumber(c[1]) and not (c[2] and now >= versionNumber(c[2])) end
  if format.numbered and not format.places then error('the places of the properties in ' .. version .. ' are not known', 0) end
  return format
end

characters.options = { convert = function(x, y, z) return { x * 100, z * 100, y * 100 } end, uvFromTop = true, animate = 'bones' }

function characters.supported()
  local version = tostring(System.GetEngineVersion()):match('^%d+%.%d+') or 'unknown'
  local kind = containers.used() and 'containers' or 'pak'
  if tested[kind][version] then return version, kind end
  return nil, ('characters can only move in games made with Unreal 4.26, 4.27 and 5.3, or with 5.4 and .utoc files; this is %s with %s'):format(version, kind == 'pak' and 'paks' or '.utoc files')
end

-- ---- matrices: 12 numbers, where x, y and z go, and then the origin ----
local function multiply(a, b)
  local out = {}
  for c = 0, 9, 3 do
    local x, y, z = b[c + 1], b[c + 2], b[c + 3]
    for r = 1, 3 do out[c + r] = a[r] * x + a[r + 3] * y + a[r + 6] * z + (c == 9 and a[r + 9] or 0) end
  end
  return out
end

local function determinant(m)
  return m[1] * (m[5] * m[9] - m[8] * m[6]) - m[4] * (m[2] * m[9] - m[8] * m[3]) + m[7] * (m[2] * m[6] - m[5] * m[3])
end

local function inverse(m)
  local a, b, c, d, e, f, g, h, i, x, y, z = table.unpack(m)
  local by = determinant(m)
  if math.abs(by) < 1e-30 then error('a bone has no size', 0) end
  by = 1 / by
  local o = { (e * i - h * f) * by, (h * c - b * i) * by, (b * f - e * c) * by, (g * f - d * i) * by, (a * i - g * c) * by, (d * c - a * f) * by,
    (d * h - g * e) * by, (g * b - a * h) * by, (a * e - d * b) * by }
  o[10], o[11], o[12] = -(o[1] * x + o[4] * y + o[7] * z), -(o[2] * x + o[5] * y + o[8] * z), -(o[3] * x + o[6] * y + o[9] * z)
  return o
end

local function matrixOf(node)
  local t, s = node.translation, node.scale
  local x, y, z, w = table.unpack(node.rotation)
  return {
    (1 - 2 * (y * y + z * z)) * s[1], 2 * (x * y + z * w) * s[1], 2 * (x * z - y * w) * s[1],
    2 * (x * y - z * w) * s[2], (1 - 2 * (x * x + z * z)) * s[2], 2 * (y * z + x * w) * s[2],
    2 * (x * z + y * w) * s[3], 2 * (y * z - x * w) * s[3], (1 - 2 * (x * x + y * y)) * s[3],
    t[1], t[2], t[3] }
end

-- The place, rotation and size that make a matrix.
local function partsOf(m)
  local s, r = {}, {}
  for c = 0, 2 do s[c + 1] = (m[c * 3 + 1] ^ 2 + m[c * 3 + 2] ^ 2 + m[c * 3 + 3] ^ 2) ^ 0.5 end
  if determinant(m) < 0 then s[1] = -s[1] end
  for k = 1, 9 do local by = s[(k - 1) // 3 + 1] r[k] = by ~= 0 and m[k] / by or 0 end
  local x, y, z, w = r[1] - r[5] - r[9], r[5] - r[1] - r[9], r[9] - r[1] - r[5], r[1] + r[5] + r[9]
  local q
  if w >= x and w >= y and w >= z then q = { r[6] - r[8], r[7] - r[3], r[2] - r[4], 1 + w }
  elseif x >= y and x >= z then q = { 1 + x, r[2] + r[4], r[7] + r[3], r[6] - r[8] }
  elseif y >= z then q = { r[2] + r[4], 1 + y, r[6] + r[8], r[7] - r[3] }
  else q = { r[7] + r[3], r[6] + r[8], 1 + z, r[2] - r[4] } end
  local long = (q[1] ^ 2 + q[2] ^ 2 + q[3] ^ 2 + q[4] ^ 2) ^ 0.5
  for k = 1, 4 do q[k] = q[k] / long end
  return { translation = { m[10], m[11], m[12] }, rotation = q, scale = s }
end

-- ---- numbers ----
-- The pak needs this checksum of its list of files.
local function sha1(text)
  local a0, b0, c0, d0, e0 = 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0
  local size = #text
  text = text .. '\x80' .. rep('\0', (55 - size) % 64) .. pack('>I8', size * 8)
  local w = {}
  for at = 1, #text, 64 do
    for i = 0, 15 do w[i] = unpack('>I4', text, at + i * 4) end
    for i = 16, 79 do local x = w[i - 3] ~ w[i - 8] ~ w[i - 14] ~ w[i - 16] w[i] = (x << 1 | x >> 31) & 0xFFFFFFFF end
    local a, b, c, d, e = a0, b0, c0, d0, e0
    for i = 0, 79 do
      local f, k
      if i < 20 then f, k = b & c | ~b & d, 0x5A827999
      elseif i < 40 then f, k = b ~ c ~ d, 0x6ED9EBA1
      elseif i < 60 then f, k = b & c | b & d | c & d, 0x8F1BBCDC
      else f, k = b ~ c ~ d, 0xCA62C1D6 end
      a, b, c, d, e = ((a << 5 | a >> 27) + (f & 0xFFFFFFFF) + e + k + w[i]) & 0xFFFFFFFF, a, (b << 30 | b >> 2) & 0xFFFFFFFF, c, d
    end
    a0, b0, c0, d0, e0 = (a0 + a) & 0xFFFFFFFF, (b0 + b) & 0xFFFFFFFF, (c0 + c) & 0xFFFFFFFF, (d0 + d) & 0xFFFFFFFF, (e0 + e) & 0xFFFFFFFF
  end
  return pack('>I4I4I4I4I4', a0, b0, c0, d0, e0)
end

-- A quick checksum, to recognize a file.
local function checksum(text, sum)
  for i = 1, #text - 7, 8 do
    sum = (sum ~ unpack('<i8', text, i)) * 0x100000001B3
    sum = sum ~ sum >> 29
  end
  for i = #text - #text % 8 + 1, #text do sum = (sum ~ text:byte(i)) * 0x100000001B3 end
  return sum ~ sum >> 32
end

local function half(x)   -- a float of two bytes
  local bits = unpack('<I4', pack('<f', x))
  local sign, power, rest = bits >> 16 & 0x8000, (bits >> 23 & 255) - 112, bits & 0x7FFFFF
  if power >= 31 then return sign | 0x7BFF end
  if power <= 0 then
    if power < -10 then return sign end
    local shift = 14 - power
    return sign | ((rest | 0x800000) + (1 << shift - 1)) >> shift
  end
  return math.min((power << 10 | rest >> 13) + (rest >> 12 & 1), 0x7BFF) | sign
end

local function byte(x) return floor(math.max(-1, math.min(1, x)) * 127 + 0.5) end
local function text(s) return pack('<i4', #s + 1) .. s .. '\0' end
local function bulk(size, bytes) return pack('<i4i4', size, #bytes // size) .. bytes end
local function shorts(list)
  local out = {}
  for i, v in ipairs(list) do out[i] = pack('<I2', v) end
  return pack('<i4', #list) .. table.concat(out)
end

-- ---- files of the engine ----
local Package = {}
Package.__index = Package

local function newPackage(format, path, id)
  local p = setmetatable({ format = format, path = path, id = id, names = {}, known = {}, imports = {}, sources = {}, exports = {} }, Package)
  p.engine = p:import('/Script/CoreUObject', 'Package', 0, '/Script/Engine')
  return p
end

-- 'arm_2' is stored as 'arm' and the number 3; capitals make no difference.
function Package:name(s)
  local base, digits = s:match('^(.+)_(%d+)$')
  local number = 0
  if base and #digits < 9 and (digits == '0' or digits:sub(1, 1) ~= '0') then s, number = base, tonumber(digits) + 1 end
  local index = self.known[s:lower()]
  if not index then
    index = #self.names
    self.names[index + 1], self.known[s:lower()] = s, index
  end
  return pack('<i4i4', index, number)
end

function Package:import(from, class, outer, name)
  self.imports[#self.imports + 1] = self:name(from) .. self:name(class) .. pack('<i4', outer) .. self:name(name) .. (self.format.optional and '\0\0\0\0' or '')
  local owner = self.sources[-outer]
  self.sources[#self.imports] = { package = owner and owner.package or name, object = owner and name }
  return -#self.imports
end

function Package:class(name)   -- and the object with its defaults
  return self:import('/Script/CoreUObject', 'Class', self.engine, name), self:import('/Script/Engine', name, self.engine, 'Default__' .. name)
end

function Package:asset(class, path)
  return self:import('/Script/Engine', class, self:import('/Script/CoreUObject', 'Package', 0, path), path:match('[^/]*$'))
end

-- What is needed first: two lists before its contents are read, and two before it is made.
function Package:export(class, name, flags, data, needs, outer)
  local own, default = self:class(class)
  if self.format.overrides then data = '\0\0\0\0' .. data end
  self.exports[#self.exports + 1] = { class = own, default = default, outer = outer or 0, title = name, name = self:name(name), flags = flags, data = data,
    needs = { needs[1] or {}, needs[2] or {}, { own, default }, outer and { outer } or {} } }
end

-- Numbered properties: which ones follow. Each pair of bytes says how many are left out, and how many come after those.
function Package:numbers(class, names)
  local list, out, at, i = {}, {}, 0, 1
  for k, name in ipairs(names) do list[k] = self.format.places[class][name] or error(class .. ' has no known place for ' .. name, 0) end
  table.sort(list)
  while i <= #list do
    local first, count = list[i], 1
    while list[i + count] == first + count do count = count + 1 end
    i = i + count
    out[#out + 1] = pack('<I2', first - at | (i > #list and 256 or 0) | count << 9)
    at = first + count
  end
  return table.concat(out)
end

-- Properties with their names.
function Package:property(name, kind, value, extra)
  return self:name(name) .. self:name(kind) .. pack('<i4i4', #value, 0) .. (extra or '') .. '\0' .. value
end

function Package:list(name, struct, items)
  local all = table.concat(items)
  local head = self:name(name) .. self:name('StructProperty') .. pack('<i4i4', #all, 0) .. self:name(struct) .. rep('\0', 17)
  return self:property(name, 'ArrayProperty', pack('<i4', #items) .. head .. all, self:name('StructProperty'))
end

-- The .uasset and .uexp files.
function Package:bytes()
  local format = self.format
  local none = self:name('None')   -- must be there, even if nothing uses it
  local names, needs, contents, size = {}, {}, {}, 0
  for i, n in ipairs(self.names) do names[i] = text(n) .. '\0\0\0\0' end
  names = table.concat(names)
  for i, e in ipairs(self.exports) do
    e.first, e.at = #needs, size
    for _, list in ipairs(e.needs) do for _, index in ipairs(list) do needs[#needs + 1] = pack('<i4', index) end end
    contents[i], size = e.data, size + #e.data
  end
  local imports = table.concat(self.imports)

  local function exports(total)
    local out = {}
    for i, e in ipairs(self.exports) do
      out[i] = table.concat {
        pack('<i4i4i4i4', e.class, 0, e.default, e.outer), e.name, pack('<I4i8i8', e.flags, #e.data, total + e.at), rep('\0', 12),
        format.exportId and rep('\0', 16) or '',
        format.inherited and pack('<i4', 0) or '',
        pack('<i4i4i4', 0, 1, e.outer == 0 and 1 or 0),
        format.optional and pack('<i4', 0) or '',
        pack('<i4i4i4i4i4', e.first, #e.needs[1], #e.needs[2], #e.needs[3], #e.needs[4]) }
    end
    return table.concat(out)
  end

  -- `start` is the size of the head itself, and `total` that of the whole file.
  local function head(start)
    local importsAt = start + #names
    local exportsAt = importsAt + #imports
    local dependsAt = exportsAt + #exports(0)
    local registryAt = dependsAt + #self.exports * 4
    local needsAt = registryAt + 4
    local total = needsAt + #needs * 4
    return table.concat {
      pack('<I4i4', 0x9E2A83C1, format.secondVersion and -8 or -7), rep('\0', 8), format.secondVersion and pack('<i4', 0) or '', rep('\0', 8),
      pack('<i4', total), text(format.ownName and self.path or 'None'), pack('<I4i4i4', format.numbered and 0x80002200 or 0x80000000, #self.names, start),
      format.softPaths and pack('<i4i4', 0, importsAt) or '',
      pack('<i4i4i4i4i4i4i4', 0, 0, #self.exports, exportsAt, #self.imports, importsAt, dependsAt), rep('\0', 16),
      self.id, pack('<i4i4i4', 1, #self.exports, #self.names), rep('\0', 36), self.id:sub(1, 4), rep('\0', 4),
      pack('<i4i8i4i4i4i4', registryAt, total + size, 0, 0, #needs, needsAt),
      format.namesInData and pack('<i4i8', #self.names, -1) or '',
      format.dataList and pack('<i4', -1) or '' }, total
  end
  local first, total = head(#head(0))
  return table.concat { first, names, imports, exports(total), rep('\0', #self.exports * 4 + 4), table.concat(needs) }, table.concat(contents) .. tag
end

-- The same for a container, and what else it needs.
function Package:contained()
  return containers.package { path = self.path, name = self:name(self.path), names = self.names, imports = self.sources, exports = self.exports }
end

-- ---- the model ----
-- Names as the engine has them: each only once, and without letters that some games cannot show.
local function plainNames(list, other)
  local used, out = { none = true }, {}
  for i, s in ipairs(list) do
    s = s:gsub('[^%w_ %-]', '_'):sub(1, 60)
    if s == '' then s = other end
    local name, n = s, 1
    while used[name:lower()] do n = n + 1 name = s .. '_' .. n end
    used[name:lower()], out[i] = true, name
  end
  return out
end

-- Turns each point of a part so that a normal map fits: along the picture, and with its green upwards, as GLB files have it.
local function alongPicture(mesh, part, first)
  local along, up = {}, {}
  for i = 1, part.count * 3 do along[i], up[i] = 0, 0 end
  for k = 1, #part.triangles, 12 do
    local p, q, r = unpack('<i4i4i4', part.triangles, k)
    local x, y, z = unpack('<fff', mesh.points[first + p + 1])
    local x1, y1, z1 = unpack('<fff', mesh.points[first + q + 1])
    local x2, y2, z2 = unpack('<fff', mesh.points[first + r + 1])
    local s, t = unpack('<ff', part.uvs, p * 8 + 1)
    local s1, t1 = unpack('<ff', part.uvs, q * 8 + 1)
    local s2, t2 = unpack('<ff', part.uvs, r * 8 + 1)
    x1, y1, z1, x2, y2, z2, s1, t1, s2, t2 = x1 - x, y1 - y, z1 - z, x2 - x, y2 - y, z2 - z, s1 - s, t1 - t, s2 - s, t2 - t
    local way = s1 * t2 - s2 * t1 < 0 and -1 or 1
    local a = { (x1 * t2 - x2 * t1) * way, (y1 * t2 - y2 * t1) * way, (z1 * t2 - z2 * t1) * way }
    local b = { (x1 * s2 - x2 * s1) * way, (y1 * s2 - y2 * s1) * way, (z1 * s2 - z2 * s1) * way }   -- t goes down
    for _, corner in ipairs { p, q, r } do
      for i = 1, 3 do along[corner * 3 + i], up[corner * 3 + i] = along[corner * 3 + i] + a[i], up[corner * 3 + i] + b[i] end
    end
  end
  for v = 0, part.count - 1 do
    local old = mesh.turns[first + v + 1]
    local nx, ny, nz = unpack('<bbb', old, 5)
    nx, ny, nz = nx / 127, ny / 127, nz / 127
    local x, y, z = along[v * 3 + 1], along[v * 3 + 2], along[v * 3 + 3]
    local dot = x * nx + y * ny + z * nz
    x, y, z = x - nx * dot, y - ny * dot, z - nz * dot
    local long = (x * x + y * y + z * z) ^ 0.5
    if long > 0 then
      x, y, z = x / long, y / long, z / long
      local side = (ny * z - nz * y) * up[v * 3 + 1] + (nz * x - nx * z) * up[v * 3 + 2] + (nx * y - ny * x) * up[v * 3 + 3]
      mesh.turns[first + v + 1] = pack('<bbbb', byte(x), byte(y), byte(z), 127) .. old:sub(5, 7) .. pack('<b', side < 0 and -127 or 127)
    end
  end
end

-- The skeleton, and all points where they are when the skeleton is in its own pose.
local function assemble(model)
  local nodes, bones = model.nodes, {}
  local roots, fixed = 0, false
  for _, node in ipairs(nodes) do if not node.parent then roots = roots + 1 end end
  for _, part in ipairs(model.parts) do if not part.skin and not part.node then fixed = true end end
  local shift = (roots > 1 or fixed) and 1 or 0   -- there can be only one root, and it must not move what stands still
  if shift == 1 then bones[1] = { name = 'root', parent = 0, translation = { 0, 0, 0 }, rotation = { 0, 0, 0, 1 }, scale = { 1, 1, 1 } } end
  for i, node in ipairs(nodes) do
    bones[i + shift] = { name = node.name, parent = node.parent and node.parent + shift or shift, translation = node.translation, rotation = node.rotation, scale = node.scale }
  end
  local names = {}
  for i, b in ipairs(bones) do
    names[i], b.rest = b.name, matrixOf(b)
    if b.parent > 0 then b.rest = multiply(bones[b.parent].rest, b.rest) end
  end
  for i, name in ipairs(plainNames(names, 'bone')) do bones[i].name = name end

  -- The pose in which the skin was put on the bones, turned and moved to where the model stands.
  local skins = {}
  for _, part in ipairs(model.parts) do
    local skin = part.skin
    if skin and not skins[skin] then
      local binds, body = {}, nil
      for n, node in ipairs(skin.nodes) do
        local a, b, c, _, d, e, f, _, g, h, i, _, x, y, z = unpack('<ffffffffffffffff', skin.binds, n * 64 - 63)
        binds[n] = { a, b, c, d, e, f, g, h, i, x, y, z }
        local bone = bones[node + shift]
        if not body and bone.pose then body = multiply(bone.pose, binds[n]) end
      end
      body = body or multiply(bones[skin.nodes[1] + shift].rest, binds[1])
      local same, moved = true, {}
      for n, node in ipairs(skin.nodes) do
        local bone = bones[node + shift]
        bone.pose = bone.pose or multiply(body, inverse(binds[n]))
        moved[n] = multiply(bone.pose, binds[n])
        for k = 1, 12 do if math.abs(moved[n][k] - body[k]) > (k > 9 and 0.01 or 1e-4) then same = false end end
      end
      skins[skin] = { body = same and body, moved = moved }
    end
  end
  for _, b in ipairs(bones) do
    local own = matrixOf(b)
    local above = bones[b.parent]
    if b.pose then b.own = partsOf(above and multiply(inverse(above.pose), b.pose) or b.pose)
    else b.pose, b.own = above and multiply(above.pose, own) or own, b end
  end

  local function size(m) return math.max(m[1] ^ 2 + m[2] ^ 2 + m[3] ^ 2, m[4] ^ 2 + m[5] ^ 2 + m[6] ^ 2, m[7] ^ 2 + m[8] ^ 2 + m[9] ^ 2) end
  local low, high = { math.huge, math.huge, math.huge }, { -math.huge, -math.huge, -math.huge }
  local function reach(bone, place)   -- makes room for what it moves when it is there
    if not bone.far then return end
    local by = (bone.far * size(place) / size(bone.pose)) ^ 0.5
    for k = 1, 3 do low[k], high[k] = math.min(low[k], place[k + 9] - by), math.max(high[k], place[k + 9] + by) end
  end
  local mesh = { sections = {}, points = {}, turns = {}, uvs = {}, weights = {}, triangles = {}, count = 0 }
  local slots = {}
  for i, part in ipairs(model.parts) do slots[i] = part.name end
  slots = plainNames(slots, 'material')
  for number, part in ipairs(model.parts) do
    local skin = skins[part.skin]
    local matrix = skin and skin.body or not skin and part.node and bones[part.node + shift].pose or { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 }
    local used, map, most, first = {}, {}, 1, mesh.count
    local function slot(bone)
      if not used[bone] then
        map[#map + 1] = bone - 1
        used[bone] = #map - 1
      end
      return used[bone]
    end
    local a, b, c, d, e, f, g, h, i, tx, ty, tz = table.unpack(matrix)
    local mirror = determinant(matrix) < 0 and -1 or 1
    local owner = not skin and slot(part.node and part.node + shift or 1)
    local function far(bone, x, y, z)   -- the squared distance to a bone that moves this point
      local p = bone.pose
      local by = (x - p[10]) ^ 2 + (y - p[11]) ^ 2 + (z - p[12]) ^ 2
      if by > (bone.far or 0) then bone.far = by end
    end
    for v = 0, part.count - 1 do
      local x, y, z = unpack('<fff', part.points, v * 12 + 1)
      local nx, ny, nz = unpack('<fff', part.normals, v * 12 + 1)
      local weights, moving = '\0\0\0\0\xFF\0\0\0', nil
      if skin then
        local w = { unpack('<ffffi4i4i4i4', part.bones, v * 32 + 1) }
        local left, share = 255, {}
        for k = 1, 4 do share[k] = math.min(floor(w[k] * 255 + 0.5), left) left = left - share[k] end
        share[1] = share[1] + left
        for k = 1, 4 do
          if share[k] > 0 then w[k + 4], most = slot(part.skin.nodes[w[k + 4] + 1] + shift), math.max(most, k) else w[k + 4], w[k] = 0, nil end
        end
        if #map > 255 then error('one material is moved by more than 255 bones', 0) end
        if not skin.body then
          local m = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }
          local _, _, _, _, j1, j2, j3, j4 = unpack('<ffffi4i4i4i4', part.bones, v * 32 + 1)
          for k, j in ipairs { j1, j2, j3, j4 } do for n = 1, 12 do m[n] = m[n] + skin.moved[j + 1][n] * share[k] / 255 end end
          a, b, c, d, e, f, g, h, i, tx, ty, tz = table.unpack(m)
        end
        moving = w
        weights = pack('<BBBBBBBB', w[5], w[6], w[7], w[8], share[1], share[2], share[3], share[4])
      elseif owner > 0 then weights = pack('<BBBBBBBB', owner, 0, 0, 0, 255, 0, 0, 0) end
      x, y, z = a * x + d * y + g * z + tx, b * x + e * y + h * z + ty, c * x + f * y + i * z + tz
      if moving then for k = 1, 4 do if moving[k] then far(bones[map[moving[k + 4] + 1] + 1], x, y, z) end end
      else far(bones[map[1] + 1], x, y, z) end
      -- Normals stay at a right angle to the faces, also if the sizes differ.
      nx, ny, nz = mirror * ((e * i - h * f) * nx + (h * c - b * i) * ny + (b * f - e * c) * nz), mirror * ((g * f - d * i) * nx + (a * i - g * c) * ny + (d * c - a * f) * nz),
        mirror * ((d * h - g * e) * nx + (g * b - a * h) * ny + (a * e - d * b) * nz)
      local long = (nx * nx + ny * ny + nz * nz) ^ 0.5
      if long > 0 then nx, ny, nz = nx / long, ny / long, nz / long else nx, ny, nz = 0, 0, 1 end
      local sx, sy, sz   -- any direction along the surface
      if math.abs(nz) < 0.9 then sx, sy, sz = ny, -nx, 0 else sx, sy, sz = 0, nz, -ny end
      long = (sx * sx + sy * sy + sz * sz) ^ 0.5
      local at = first + v + 1
      mesh.points[at] = pack('<fff', x, y, z)
      mesh.turns[at] = pack('<bbbbbbbb', byte(sx / long), byte(sy / long), byte(sz / long), 127, byte(nx), byte(ny), byte(nz), 127)
      local s, t = unpack('<ff', part.uvs, v * 8 + 1)
      mesh.uvs[at], mesh.weights[at] = pack('<I2I2', half(s), half(t)), weights
      if x < low[1] then low[1] = x end
      if y < low[2] then low[2] = y end
      if z < low[3] then low[3] = z end
      if x > high[1] then high[1] = x end
      if y > high[2] then high[2] = y end
      if z > high[3] then high[3] = z end
    end
    mesh.count = first + part.count
    if part.look and part.look.bumps then alongPicture(mesh, part, first) end
    local from = #mesh.triangles
    for k = 1, #part.triangles, 12 do
      local p, q, r = unpack('<i4i4i4', part.triangles, k)
      if mirror < 0 then q, r = r, q end
      mesh.triangles[#mesh.triangles + 1] = { p + first, q + first, r + first }
    end
    mesh.sections[number] = { from = from * 3, faces = #mesh.triangles - from, first = first, count = part.count, map = map, most = most, slot = slots[number] }
  end
  mesh.low, mesh.high, mesh.reach = low, high, reach
  return bones, mesh, shift
end

-- Every bone at every frame: a list of { place, rotation, size } for each, three numbers per frame.
local function bake(model, bones, shift, mesh)
  local out, now = {}, {}
  local player = animate(model, function(i, node) now[i] = node end, function() return 0 end)
  for number, animation in ipairs(model.animations) do
    local frames = math.max(floor(animation.duration * rate + 0.5), 1) + 1
    local tracks, sized = {}, false
    for i, b in ipairs(bones) do
      tracks[i] = { {}, {}, {} }
      for k = 1, 3 do if math.abs(b.own.scale[k] - 1) > 1e-4 then sized = true end end
    end
    for frame = 1, frames do
      player:at(number, animation.duration * (frame - 1) / (frames - 1))
      local places = frame % 5 == 1 and {}   -- how far it moves
      for i, b in ipairs(bones) do
        local node = i > shift and now[i - shift] or b
        local t, q, s = node.translation, node.rotation, node.scale
        local sign = q[4] < 0 and -1 or 1   -- the fourth number is not stored, and taken to be positive
        local track = tracks[i]
        track[1][frame], track[2][frame], track[3][frame] = pack('<fff', t[1], t[2], t[3]), pack('<fff', q[1] * sign, q[2] * sign, q[3] * sign), pack('<fff', s[1], s[2], s[3])
        if math.abs(s[1] - 1) > 1e-4 or math.abs(s[2] - 1) > 1e-4 or math.abs(s[3] - 1) > 1e-4 then sized = true end
        if places then
          places[i] = matrixOf(node)
          if b.parent > 0 then places[i] = multiply(places[b.parent], places[i]) end
          mesh.reach(b, places[i])
        end
      end
    end
    out[number] = { name = animation.name, frames = frames, tracks = tracks, sized = sized }
  end
  return out
end

-- ---- the three kinds of files ----
local function boneList(p, bones)
  local real = p.format.doubles and '<dddddddddd' or '<ffffffffff'
  local tree, poses, names = {}, {}, {}
  for i, b in ipairs(bones) do
    local name, o = p:name(b.name), b.own
    tree[i], names[i] = name .. pack('<i4', b.parent - 1), name .. pack('<i4', i - 1)
    poses[i] = pack(real, o.rotation[1], o.rotation[2], o.rotation[3], o.rotation[4], o.translation[1], o.translation[2], o.translation[3], o.scale[1], o.scale[2], o.scale[3])
  end
  local n = pack('<i4', #bones)
  return n .. table.concat(tree) .. n .. table.concat(poses) .. n .. table.concat(names)
end

local function skeletonFile(format, path, id, bones)
  local p, name = newPackage(format, path, id), path:match('[^/]*$')
  local function rest()
    return boneList(p, bones) .. pack('<i4', 0) .. id .. (format.curveNames and pack('<i4', 1) .. p:name('AnimationCurves') or '') .. pack('<i4', 0) .. '\x01\0'
  end
  if format.numbered then
    p:export('AnimCurveMetaData', 'AnimCurveMetaData_0', 8, '\x01\x01\0\0\0\0', {}, 2)
    p:export('Skeleton', name, 3, p:numbers('Skeleton', { 'BoneTree', 'AssetUserData' }) .. pack('<i4', #bones) .. rep('\x80\x03\x01', #bones) .. pack('<i4i4i4', 1, 1, 0) .. rest(), { {}, { 1 } })
  else
    local each, none = {}, p:name('None')
    for i = 1, #bones do each[i] = none end
    p:export('Skeleton', name, 11, p:list('BoneTree', 'BoneNode', each) .. none .. pack('<i4', 0) .. rest(), {})
  end
  return p
end

local function meshFile(format, path, skeletonPath, id, bones, mesh)
  local p = newPackage(format, path, id)
  local skeleton = p:asset('Skeleton', skeletonPath)
  local out = {}
  local function add(s) out[#out + 1] = s end
  local none = p:name('None')
  if format.numbered then add(p:numbers('SkeletalMesh', { 'Skeleton', 'LODInfo' }) .. pack('<i4i4', skeleton, 1) .. '\x01\x01')
  else add(p:property('Skeleton', 'ObjectProperty', pack('<i4', skeleton)) .. p:list('LODInfo', 'SkeletalMeshLODInfo', { none }) .. none) end
  add(pack('<i4', 0) .. '\x01\0')
  local low, high, middle, reach = mesh.low, mesh.high, {}, {}
  for k = 1, 3 do middle[k], reach[k] = (low[k] + high[k]) / 2, (high[k] - low[k]) / 2 * 1.05 end
  add(pack(format.doubles and '<ddddddd' or '<fffffff', middle[1], middle[2], middle[3], reach[1], reach[2], reach[3], (reach[1] ^ 2 + reach[2] ^ 2 + reach[3] ^ 2) ^ 0.5))
  add(pack('<i4', #mesh.sections))
  for _, s in ipairs(mesh.sections) do add(pack('<i4', 0) .. p:name(s.slot) .. pack('<i4i4i4ffff', 0, 1, 0, 100, 0, 0, 0)) end   -- the material comes later
  add(boneList(p, bones) .. pack('<i4i4', 1, 1))

  local all, active, needed = {}, {}, {}
  for i = 1, #bones do all[i] = i - 1 end
  add('\x01\0' .. pack('<i4i4', 0, 1) .. shorts(all) .. pack('<i4', #mesh.sections))
  for number, s in ipairs(mesh.sections) do
    add((format.twins and '\x01\0' or '\x01\x01') .. pack('<I2I4I4I4BI4', number - 1, s.from, s.faces, 0, 1, 1) .. (format.seenByRays and pack('<I4', 1) or '') .. pack('<I4i4', s.first, 0) .. shorts(s.map) ..
      pack('<i4i4i2', s.count, s.most, -1) .. rep('\0', 16) .. pack('<i4', -1))
    if format.twins then add(pack('<i4I4i4', 1, 0, s.count) .. rep('\0', 8 * s.count)) end
    add(pack('<i4', 0))
    for _, bone in ipairs(s.map) do
      bone = bone + 1
      while bone > 0 and not needed[bone] do needed[bone], bone = true, bones[bone].parent end
    end
  end
  for i = 1, #bones do if needed[i] then active[#active + 1] = i - 1 end end
  add(shorts(active))

  local size, corners, around = mesh.count > 65535 and 4 or 2, {}, {}
  local three = size == 4 and '<I4I4I4' or '<I2I2I2'
  local twelve = '<' .. rep(size == 4 and 'I4' or 'I2', 12)
  for k, t in ipairs(mesh.triangles) do
    local a, b, c = t[1], t[2], t[3]
    corners[k] = pack(three, a, b, c)
    if format.edges then around[k] = pack(twelve, a, b, c, a, b, b, c, c, a, a, b, c) end
  end
  local n = mesh.count
  local data = table.concat {
    '\x01\0', pack('<B', size), bulk(size, table.concat(corners)), pack('<i4i4', 12, n), bulk(12, table.concat(mesh.points)),
    '\x01\0', pack('<i4i4i4i4', 1, n, 0, 0), bulk(8, table.concat(mesh.turns)), bulk(4, table.concat(mesh.uvs)),
    '\x01\0', pack('<i4i4i4i4i4', 0, 4, 4 * n, n, 0), format.wideWeights and pack('<i4', 0) or '', bulk(1, table.concat(mesh.weights)),
    '\x01\0', pack('<i4i4i4', 0, 4, 0), format.edges and pack('<B', size) .. bulk(size, table.concat(around)) or '',
    pack('<i4', 0),   -- other sets of weights
    format.rayTracing and pack('<i4', 0) or '', format.packedMorphs and pack('<i4', 0) or '', format.pointAttributes and pack('<i4', 0) or '',
    format.halfEdges and '\x01\x01' or '' }
  add(pack('<I4', #data) .. data .. '\x01\x01\0\0\0\0')
  p:export('SkeletalMesh', path:match('[^/]*$'), 11, table.concat(out), { { skeleton } })
  return p
end

local function animationFile(format, path, skeletonPath, id, skeletonId, bones, animation)
  local p = newPackage(format, path, id)
  local skeleton = p:asset('Skeleton', skeletonPath)
  local folder = '/Engine/Animation/'
  local forBones, forCurves = p:asset('AnimBoneCompressionSettings', folder .. 'DefaultAnimBoneCompressionSettings'), p:asset('AnimCurveCompressionSettings', folder .. 'DefaultAnimCurveCompressionSettings')
  local frames, count = animation.frames, #bones
  local long = (frames - 1) / rate

  local stream, size, offsets, sizes, map = {}, 0, {}, {}, {}
  local function track(list)   -- one key if nothing changes
    local first, same = list[1], true
    for k = 2, frames do if list[k] ~= first then same = false break end end
    local at = size
    stream[#stream + 1] = pack('<I4', 1 << 28 | 7 << 24 | (same and 1 or frames)) .. (same and first or table.concat(list))
    size = size + #stream[#stream]
    return pack('<i4', at)
  end
  for i, t in ipairs(animation.tracks) do
    offsets[i] = track(t[1]) .. track(t[2])
    if animation.sized then sizes[i] = track(t[3]) end
    map[i] = pack('<i4', i - 1)
  end
  local bytes = table.concat(offsets) .. table.concat(sizes) .. table.concat(stream)

  local head, needs
  if format.numbered then
    local forFrames = p:asset('VariableFrameStrippingSettings', folder .. 'DefaultVariableFrameStrippingSettings')
    head = p:numbers('AnimSequence', { 'BoneCompressionSettings', 'CurveCompressionSettings', 'VariableFrameStrippingSettings', 'TargetFrameRate',
      'PlatformTargetFrameRate', 'SequenceLength', 'RateScale', 'Skeleton' }) .. pack('<i4i4i4', forBones, forCurves, forFrames) .. '\0\x03' .. pack('<i4i4i4i4ffi4', rate, 1, rate, 1, long, 1, skeleton)
    needs = { { forCurves, forBones, forFrames }, { skeleton } }
  else
    local tracks, none = {}, p:name('None')
    for i = 1, count do tracks[i] = p:property('BoneTreeIndex', 'IntProperty', map[i]) .. none end
    head = p:property('NumFrames', 'IntProperty', pack('<i4', frames)) .. p:list('TrackToSkeletonMapTable', 'TrackToSkeletonMap', tracks) ..
      p:property('BoneCompressionSettings', 'ObjectProperty', pack('<i4', forBones)) .. p:property('CurveCompressionSettings', 'ObjectProperty', pack('<i4', forCurves)) ..
      p:property('SequenceLength', 'FloatProperty', pack('<f', long)) .. p:property('Skeleton', 'ObjectProperty', pack('<i4', skeleton)) .. none
    needs = { { forCurves, forBones }, { skeleton } }
  end
  local curves = folder .. 'DefaultAnimCurveCompressionSettings.DefaultAnimCurveCompressionSettings:CurveCompressionCodec'
  p:export('AnimSequence', path:match('[^/]*$'), format.numbered and 11 or 3, table.concat { head, pack('<i4', 0), skeletonId, '\x01\0', pack('<i4i4i4', 1, frames * count * 40, count), table.concat(map),
    pack('<i4i4i4', 0, #bytes, 0), bytes, text('AnimCompress_PerTrackCompression_0'), text(curves), pack('<i4i4', 0, frames), '\x02\x06\x06\x06',
    pack('<i4i4i4i4i4', size, 2 * count, #sizes, animation.sized and 1 or 2, 0) }, needs)
  return p
end

-- ---- the pak ----
local function pakIndex(project, count, list, at)
  local index = text('../../../' .. project .. '/Content/') .. pack('<i4', count) .. list
  return index .. pack('<I4I4i8i8', 0x5A6F12E1, 3, at, #index) .. sha1(index)
end

local function writePak(file, project, files)
  local part = file .. '.part'   -- so that there is never half of a file with the right name
  local out, problem = io.open(part, 'wb')
  if not out then return nil, problem end
  local at, list = 0, {}
  local function entry(offset, size) return pack('<i8i8i8i4', offset, size, size, 0) .. rep('\0', 25) end   -- checksums of the files are not looked at
  local ok = true
  for _, f in ipairs(files) do
    ok = ok and out:write(entry(0, #f[2]), f[2])
    list[#list + 1] = text(f[1]) .. entry(at, #f[2])
    at = at + 53 + #f[2]
  end
  ok = ok and out:write(pakIndex(project, #files, table.concat(list), at))
  ok = out:close() and ok
  if ok then return os.rename(part, file) end
  os.remove(part)
  return nil, 'cannot write ' .. part
end

-- Everything for a model, as a list of { path, package }. `folder` is where the game finds it, such as '/Game/LudoLens/robot'.
local function packages(model, version, folder, sum)
  local format = formatOf(version)
  local bones, mesh, shift = assemble(model)
  local animations = bake(model, bones, shift, mesh)
  local function id(n) return pack('<i8i8', checksum(folder, sum + n), checksum(folder, sum - n - 1)) end
  local skeleton = folder .. '/Skeleton'
  local out = { skeletonFile(format, skeleton, id(0), bones), meshFile(format, folder .. '/Mesh', skeleton, id(1), bones, mesh) }
  for i, a in ipairs(animations) do out[i + 2] = animationFile(format, folder .. '/Animation' .. i, skeleton, id(i + 1), id(0), bones, a) end
  return out
end

local writers = {}
function writers.pak(file, project, list)
  local files = {}
  for _, p in ipairs(list) do
    local head, body = p:bytes()
    local name = p.path:gsub('^/Game/', '')
    files[#files + 1], files[#files + 2] = { name .. '.uasset', head }, { name .. '.uexp', body }
  end
  return writePak(file, project, files)
end

function writers.containers(file, project, list)
  local all = {}
  for i, p in ipairs(list) do all[i] = { p.path, p:contained() } end
  return containers.write(file, all, pakIndex(project, 0, '', 0))
end

-- The engine makes no copy of a material that is one already (many characters have such): it would hand out that of the game.
function characters.copy(component, slot, material)
  local from = material
  while tostring(Lens.classof(from)):find('MaterialInstanceDynamic') and from.Parent do from = from.Parent end
  local copy = component:CreateDynamicMaterialInstance(slot, from, 'None')
  if from ~= material then pcall(function() copy:K2_CopyMaterialInstanceParameters(material, false) end) end
  return copy
end

-- Whether a component with bones can have this material and other colours in it. For most, the game lacks the shaders, and
-- the engine shows something grey. Where it has a virtual texture, which the engine loads in pieces, other pictures do not
-- work: they give black or wrong colours. `any`: that does not matter, nor whether the texture surely has the colours.
function characters.suits(component, material, any)
  local ok, yes = pcall(function()
    local base = material:GetBaseMaterial()
    if base.bUsedWithSkeletalMesh ~= true then return false end
    local copy = characters.copy(component, 0, material)
    local name, _, sure = colourTexture(copy)
    if not name or any then return name ~= nil end
    local ok, virtual = pcall(function() return copy:K2_GetTextureParameterValue(name).VirtualTextureStreaming end)   -- since 4.23
    return sure and not (ok and virtual)
  end)
  return ok and yes
end

-- The engine's own material for GLB models, which games have by themselves since Unreal 5.3; for bones since 5.4. There is
-- one for each way to look through it, and for both sides. `look`: how it is in the file, see glb.lua; nil: the plainest.
function characters.own(look)
  local kind = look and ({ MASK = 'Mask', BLEND = 'Blend' })[look.see] or 'Opaque'
  for _, folder in ipairs { '/Interchange', '/InterchangeAssets' } do   -- the second since 5.5
    local ok, material = pcall(paks.load, folder .. '/gltf/MaterialInstances/MI_Default_' .. kind .. (look and look.double and '_DS' or ''))
    if ok and material then return material end
  end
end

local seconds = 3   -- for looking at materials; the game stands still meanwhile

-- The textures of a material that may have the colours, the most likely first.
local function textures(component, material)
  local first, all = colourTexture(characters.copy(component, 0, material))
  local names = { first }
  for _, name in ipairs(all) do
    local n = name:lower()
    if name ~= first and not (n:find('norm') or n:find('rough') or n:find('ruff') or n:find('mask') or n:find('noise')) then names[#names + 1] = name end
  end
  return names
end

-- The texture of a material that shows other pictures as they are, found by trying; or nil. The second is false if this game
-- does not let one try. `parameter`: only this one.
function characters.shows(component, material, parameter)
  local try = shows(component:GetOwner())
  if not try then return nil, false end
  local ok, name = pcall(function()
    return material:GetBaseMaterial().bUsedWithSkeletalMesh == true and try:of(material, parameter and { parameter } or textures(component, material), characters.copy) or nil
  end)
  try:close()
  return ok and name or nil, true
end

-- One of the game that shows other pictures, and which of its textures does; or nil. First what has bones in the level, then
-- anything that is loaded.
function characters.shown(component)
  local try = shows(component:GetOwner())
  if not try then return end
  local start, seen, failed = os.clock(), {}, {}
  local best, name, most = nil, nil, 0
  local function look(material)
    local key = tostring(material)
    if seen[key] then return end
    seen[key] = true
    local base = material:GetBaseMaterial()
    if base.bUsedWithSkeletalMesh ~= true or (tonumber(base.BlendMode) or 0) >= 2 then return end
    local names, kind = {}, tostring(base)
    for _, n in ipairs(textures(component, material)) do   -- many are made from the same one, and it is mostly the same with them all
      if (failed[kind .. n] or 0) < 3 then names[#names + 1] = n end
    end
    if #names == 0 then return end
    local found, good = try:of(material, names, characters.copy)
    if not found then for _, n in ipairs(names) do failed[kind .. n] = (failed[kind .. n] or 0) + 1 end end
    if good > most then best, name, most = material, found, good end
  end
  local function all(class, each)
    for _, one in ipairs(Lens.instances(Lens.class(class))) do
      if most > 200 or os.clock() - start > seconds then return end
      pcall(each, one)
    end
  end
  all('Engine.SkeletalMeshComponent', function(other)
    if other ~= component then for slot = 0, other:GetNumMaterials() - 1 do look(other:GetMaterial(slot)) end end
  end)
  all('Engine.MaterialInterface', look)
  try:close()
  return best, name
end

-- One of the game that suits, judging by names, in the same order.
function characters.material(component, any)
  local tried = {}
  local function good(material)
    local name = material and tostring(material)
    if not name or tried[name] then return false end
    tried[name] = true
    local ok, solid = pcall(function() return (tonumber(material:GetBaseMaterial().BlendMode) or 0) < 2 end)   -- one cannot look through it
    return (not ok or solid) and characters.suits(component, material, any)
  end
  for _, other in ipairs(Lens.instances(Lens.class('Engine.SkeletalMeshComponent'))) do
    local ok, material = pcall(function() return other ~= component and other:GetNumMaterials() > 0 and other:GetMaterial(0) or nil end)
    if ok and good(material) then return material end
  end
  for _, material in ipairs(Lens.instances(Lens.class('Engine.MaterialInterface'))) do
    if good(material) then return material end
  end
end

local opened = {}

-- Returns the folder with the assets, as the game sees it; or nil and the reason.
local function prepare(file, model, version, kind)
  local f = io.open(file, 'rb')
  if not f then return nil, 'cannot open ' .. file end
  local content = f:read('a')
  f:close()
  local project = System.GetGameName()
  local sum = checksum(content, checksum(project .. version .. (kind == 'pak' and '' or kind), revision))
  local key = ('%s_%016x'):format(file:match('([^/\\]*)%.%w+$'):gsub('[^%w_]', '_'):sub(1, 40), sum)
  local folder = '/Game/LudoLens/' .. key
  if opened[key] then return folder end
  local pak = (os.getenv('TEMP') or '.'):gsub('\\', '/') .. '/ludolens-' .. key .. '.pak'
  local there = io.open(pak, 'rb')
  if there then there:close()
  else
    local start = os.clock()
    local ok, done, problem = pcall(function() return writers[kind](pak, project, packages(model, version, folder, sum)) end)
    if not ok then return nil, done end
    if not done then return nil, problem end
    print(('made files for the engine out of %s in %.1f seconds'):format(file:match('[^/\\]*$'), os.clock() - start))
  end
  local done, problem = paks.open(pak)
  if not done then return nil, problem end
  opened[key] = true
  return folder
end

-- Returns nil and the reason if it does not work.
function characters.make(file, model, at, size, turn, near)
  local version, kind = characters.supported()
  if not version then return nil, kind end
  local folder, problem = prepare(file, model, version, kind)
  if not folder then return nil, problem end
  if not paks.load(folder .. '/Mesh') then return nil, 'the engine cannot load the mesh made from ' .. file end
  local actor = paks.make(folder .. '/Mesh', at, size, turn, near)
  if not actor then return nil, 'the character did not appear' end
  local component = actor.SkeletalMeshComponent
  local player = { names = {} }
  for i, a in ipairs(model.animations) do player.names[i] = a.name end

  function player:play(which, options)
    local number = which or 1
    for i, name in ipairs(self.names) do if name == which then number = i break end end
    if not self.names[number] then return false end
    local moves = paks.load(folder .. '/Animation' .. number)
    if not moves then return false end
    component:PlayAnimation(moves, not options or options.loop ~= false)
    component:SetPlayRate(options and options.speed or 1)
    return true
  end

  function player:stop() component:Stop() end

  return actor, component, player
end

return characters
