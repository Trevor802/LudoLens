-- local containers = require('unreal-iostore'): writes assets the way games since Unreal 5 store them: a .utoc file (what is
-- where), a .ucas file (the contents), and a .pak file with nothing in it, because the engine opens them through that one.
-- containers.used() tells whether the game stores its assets so. It then finds nothing in an ordinary pak.
-- containers.package(p) returns the bytes of one asset, containers.write(file, packages, pak) writes the three files.
-- unreal-characters.lua uses it. The files are those of Unreal 5.4, not compressed and not encrypted.

local pack, unpack, rep = string.pack, string.unpack, string.rep
local containers = {}

-- ---- CityHash64 ----
-- The engine finds names, assets and classes by this number. Translated from CityHash by Geoff Pike and Jyrki
-- Alakuijala, Copyright (c) 2011 Google, Inc., MIT License; see THIRD_PARTY_NOTICES.txt.
local k0, k1, k2 = 0xc3a5c85c97cb3127, 0xb492b66fbe98f273, 0x9ae16a3b2f90404f
local function turn(v, n) return v >> n | v << (64 - n) end
local function mix(v) return v ~ v >> 47 end
local function flip(v) return (unpack('>i8', pack('<i8', v))) end
local function two(u, v, m)
  m = m or 0x9ddfea08eb382d69
  local a = mix((u ~ v) * m)
  return mix((v ~ a) * m) * m
end
local function city(s)
  local n = #s
  local function f8(i) return (unpack('<i8', s, i + 1)) end
  local function f4(i) return (unpack('<I4', s, i + 1)) end
  if n <= 16 then
    local m = k2 + n * 2
    if n >= 8 then
      local a, b = f8(0) + k2, f8(n - 8)
      return two(turn(b, 37) * m + a, (turn(a, 25) + b) * m, m)
    elseif n >= 4 then return two(n + (f4(0) << 3), f4(n - 4), m)
    elseif n > 0 then
      return mix((s:byte(1) + (s:byte((n >> 1) + 1) << 8)) * k2 ~ (n + (s:byte(n) << 2)) * k0) * k2
    end
    return k2
  elseif n <= 32 then
    local m = k2 + n * 2
    local a, b, c, d = f8(0) * k1, f8(8), f8(n - 8) * m, f8(n - 16) * k2
    return two(turn(a + b, 43) + turn(c, 30) + d, a + turn(b + k2, 18) + c, m)
  elseif n <= 64 then
    local m = k2 + n * 2
    local a, b, c, d, e, f, g, h = f8(0) * k2, f8(8), f8(n - 24), f8(n - 32), f8(16) * k2, f8(24) * 9, f8(n - 8), f8(n - 16) * m
    local u, v = turn(a + g, 43) + (turn(b, 30) + c) * 9, (a + g ~ d) + f + 1
    local w, x = flip((u + v) * m) + h, turn(e + f, 42) + c
    local y, z = (flip((v + w) * m) + g) * m, e + f + c
    a = flip((x + z) * m + y) + b
    return mix((z + a) * m + d + h) * m + x
  end
  local function weak(i, a, b)
    local w, x, y, z = f8(i), f8(i + 8), f8(i + 16), f8(i + 24)
    a = a + w
    b = turn(b + a + z, 21)
    local c = a
    a = a + x + y
    b = b + turn(a, 44)
    return a + z, b + c
  end
  local x, y = f8(n - 40), f8(n - 16) + f8(n - 56)
  local z = two(f8(n - 48) + n, f8(n - 24))
  local v1, v2 = weak(n - 64, n, z)
  local w1, w2 = weak(n - 32, y + k1, x)
  x = x * k1 + f8(0)
  for i = 0, ((n - 1) & ~63) - 64, 64 do
    x = turn(x + y + v1 + f8(i + 8), 37) * k1
    y = turn(y + v2 + f8(i + 48), 42) * k1
    x = x ~ w2
    y = y + v1 + f8(i + 40)
    z = turn(z + w1, 33) * k1
    v1, v2 = weak(i, v2 * k1, x + w1)
    w1, w2 = weak(i + 32, z + w2, y + f8(i + 16))
    z, x = x, z
  end
  return two(two(v1, w1) + mix(y) * k1 + z, two(v2, w2) + x)
end

-- Of text with two bytes for each letter; here there are only plain ones.
local function idOf(s) return city((s:lower():gsub('.', '%0\0'))) end
local function engineId(package, object) return idOf(object and package .. '/' .. object or package) & (1 << 62) - 1 | 1 << 62 end

function containers.used()
  local ok, found = pcall(function()
    local System = Lens.class('Engine.KismetSystemLibrary')
    local f = io.open(System.ConvertToAbsolutePath(System.GetProjectContentDirectory() .. 'Paks/global.utoc'), 'rb')
    if f then f:close() end
    return f ~= nil
  end)
  return ok and found
end

-- ---- an asset ----
local none = -1
local algorithm = 0xC1640000

local function nameList(names)
  local hashes, sizes = {}, {}
  for i, n in ipairs(names) do hashes[i], sizes[i] = pack('<i8', city(n:lower())), pack('>I2', #n) end
  local letters = table.concat(names)
  return pack('<I4I4I8', #names, #letters, algorithm) .. table.concat(hashes) .. table.concat(sizes) .. letters
end

-- p.path: such as '/Game/Folder/Name'; p.name: that as a name of the file; p.names: all names in it.
-- p.imports: a list of { package = path, object = name or nil for the package itself }.
-- p.exports: a list of { title, name, class, default, outer, flags, data, needs }. The class and what has its defaults are
-- numbers of imports, as in an ordinary asset: -1 is the first one. `needs` has four lists of such numbers: what must be
-- read and what must exist before its contents are read, and the same before it is made.
function containers.package(p)
  local top = nameList(p.names)
  local gap = -(52 + #top + 8) % 8
  top = top .. pack('<I8', gap) .. rep('\0', gap) .. pack('<i8', 0)   -- no large data in files of its own

  local others, known, hashes, imports = {}, {}, {}, {}
  for i, m in ipairs(p.imports) do
    if m.package:find('^/Script/') then imports[i] = engineId(m.package, m.object)
    elseif not m.object then imports[i] = none
    else
      if not known[m.package] then
        others[#others + 1] = m.package
        known[m.package] = #others - 1
      end
      hashes[#hashes + 1] = pack('<i8', idOf(m.object))
      imports[i] = 1 << 63 | known[m.package] << 32 | #hashes - 1
    end
  end

  local exports, order, heads, entries, contents, at = {}, {}, {}, {}, {}, 0
  local made = {}
  local function make(i)   -- what it is part of comes first
    if made[i] then return end
    made[i] = true
    if p.exports[i].outer > 0 then make(p.exports[i].outer) end
    order[#order + 1] = pack('<I4I4', i - 1, 0)
  end
  for i, e in ipairs(p.exports) do
    make(i)
    exports[i] = pack('<i8i8', at, #e.data) .. e.name .. pack('<i8i8i8i8i8I4I4', e.outer > 0 and e.outer - 1 or none, imports[-e.class], none,
      imports[-e.default], e.outer == 0 and idOf(e.title) or 0, e.flags, 0)
    contents[i], at = e.data, at + #e.data
    local counts, first = {}, #entries
    for k = 4, 1, -1 do   -- the engine itself is always there
      counts[5 - k] = 0
      for _, index in ipairs(e.needs[k]) do
        if index > 0 or not p.imports[-index].package:find('^/Script/') then
          entries[#entries + 1] = pack('<i4', index)
          counts[5 - k] = counts[5 - k] + 1
        end
      end
    end
    heads[i] = pack('<i4i4i4i4i4', first, table.unpack(counts))
  end
  for i = 1, #p.exports do order[#order + 1] = pack('<I4I4', i - 1, 1) end

  local numbers = {}
  for i, v in ipairs(imports) do numbers[i] = pack('<i8', v) end
  local parts = { table.concat(hashes), table.concat(numbers), table.concat(exports), table.concat(order), table.concat(heads), table.concat(entries),
    #others > 0 and nameList(others) .. rep('\0', 4 * #others) or pack('<I4', 0) }
  local places, size = {}, 52 + #top
  for i, part in ipairs(parts) do places[i] = size size = size + #part end
  return table.concat { pack('<I4I4', 0, size), p.name, pack('<I4I4', 0x80002200, size), pack('<i4i4i4i4i4i4i4', table.unpack(places)), top,
    table.concat(parts), table.concat(contents), '\xC1\x83\x2A\x9E' }, others
end

-- ---- the three files ----
local block = 65536
local function save(name, data)
  local f, problem = io.open(name, 'wb')
  if not f then return nil, problem end
  local ok = f:write(data)
  ok = f:close() and ok
  if ok then return true end
  os.remove(name)
  return nil, 'cannot write ' .. name
end

-- `file` ends with .pak. `packages`: a list of { path, bytes, paths of the assets it needs }. `pak`: the bytes of an empty one.
-- That one is written last, and gets its name when it is complete: if it is there, all are.
function containers.write(file, packages, pak)
  local base = file:gsub('%.pak$', '')
  local list, id = {}, idOf(base:match('[^/\\]*$'))
  for i, p in ipairs(packages) do list[i] = { id = idOf(p[1]), data = p[2], needs = p[3] or {} } end
  table.sort(list, function(a, b) return math.ult(a.id, b.id) end)
  local ids, entries, needs, chunks = {}, {}, {}, {}
  for i, p in ipairs(list) do
    ids[i] = pack('<i8', p.id)
    entries[i] = pack('<I4I4I4I4', #p.needs, #p.needs > 0 and (#list - i + 1) * 16 + #needs * 8 or 0, 0, 0)   -- counted from here
    for _, path in ipairs(p.needs) do needs[#needs + 1] = pack('<i8', idOf(path)) end
    chunks[i] = { ids[i] .. '\0\0\0\1', p.data }
  end
  local store = table.concat(entries) .. table.concat(needs)
  chunks[#chunks + 1] = { pack('<i8', id) .. '\0\0\0\6', pack('<I4I4i8i4', 0x496f436e, 3, id, #list) .. table.concat(ids) .. pack('<i4', #store) .. store .. rep('\0', 20) }

  local names, places, blocks, data, size = {}, {}, {}, {}, 0
  for i, c in ipairs(chunks) do
    names[i], places[i] = c[1], pack('>I5I5', #blocks * block, #c[2])
    for at = 1, #c[2], block do
      local piece = c[2]:sub(at, at + block - 1)
      blocks[#blocks + 1] = pack('<I5I3I3I1', size, #piece, #piece, 0)
      data[#data + 1] = piece .. rep('\0', -#piece % 16)
      size = size + #data[#data]
    end
  end
  local ok, problem = save(base .. '.ucas', table.concat(data))
  if ok then
    ok, problem = save(base .. '.utoc', '-==--==--==--==-' .. pack('<I4I4I4I4I4I4I4I4I4I4i8', 6, 144, #chunks, #blocks, 12, 0, 32, block, 0, 1, id) .. rep('\0', 16) ..
      pack('<I4I4i8', 0, 0, -1) .. rep('\0', 48) .. table.concat(names) .. table.concat(places) .. table.concat(blocks) .. rep('\0', 33 * #chunks))
  end
  if ok then ok, problem = save(file .. '.part', pak) end
  if ok then ok, problem = os.rename(file .. '.part', file) end
  if ok then return true end
  return nil, problem
end

return containers
