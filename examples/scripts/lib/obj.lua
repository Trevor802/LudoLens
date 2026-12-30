-- Reads a 3D model from an OBJ file, which Blender and most other programs can export: 
-- local model = require('obj')(file, convert, most)
--
-- `convert(x, y, z)` turns a direction or position from the axes of the file (Y up, right-handed) into those of the game
-- and returns it as a list. `most`: how many points a part may have; nil: any number. The result, or nil and the problem:
--   model.size .low              how large it is and where its lowest corner is, in the axes of the game
--   model.parts                  one for each material, or more if it has too many points:
--     .points .normals .uvs      lists of the same length, { x, y, z } or { u, v }; v counts from the bottom
--     .triangles                 three numbers for each, which count from 0; counter-clockwise in the file
--     .name .picture .colour     from the .mtl file next to it: a file or nil, and { r, g, b } or nil

local function lines(file)
  local f, problem = io.open(file, 'rb')
  if not f then return nil, problem end
  local text = f:read('a')
  f:close()
  return text:gsub('\\\r?\n', ' '):gmatch('[^\r\n]+')
end

local function exists(file)
  local f = io.open(file, 'rb')
  if f then f:close() end
  return f ~= nil
end

-- The picture is where the .mtl file says, or else next to it: many programs write paths of the computer they ran on.
local function pictureAt(folder, name)
  if name:sub(1, 1) == '-' then name = name:match('(%S+)%s*$') end   -- options come first
  name = name:gsub('\\', '/'):gsub('%s+$', '')
  for _, file in ipairs { folder .. name, folder .. name:match('[^/]*$') } do
    if exists(file) then return file end
  end
  print('there is no picture ' .. folder .. name:match('[^/]*$'))
end

local function readMaterials(file, materials)
  local now
  for line in lines(file) or function() end do
    local word, rest = line:match('^%s*(%S+)%s+(.-)%s*$')
    if word == 'newmtl' then
      now = {}
      materials[rest] = now
    elseif now and word == 'map_Kd' then now.picture = pictureAt(file:match('^.*/'), rest)
    elseif now and word == 'Kd' then
      local r, g, b = rest:match('(%S+)%s+(%S+)%s+(%S+)')
      now.colour = { tonumber(r), tonumber(g), tonumber(b) }
    end
  end
end

return function(file, convert, most)
  local each, problem = lines(file)
  if not each then return nil, problem end
  local points, uvs, normals, materials, parts, byName = {}, {}, {}, {}, {}, {}
  local part

  local function use(name, another)
    part = byName[name]
    if part and not another then return end
    part = { name = name, points = {}, normals = {}, uvs = {}, triangles = {}, seen = {} }
    byName[name] = part
    parts[#parts + 1] = part
  end

  -- Corners of the same point, uv and normal are one vertex.
  local function vertex(key, p, t, n)
    local index = part.seen[key]
    if index then return index end
    index = #part.points
    part.seen[key] = index
    part.points[index + 1], part.uvs[index + 1], part.normals[index + 1] = points[p], uvs[t] or { 0, 0 }, n
    return index
  end

  local function face(rest)
    if not part then use('default') end
    local corners = {}
    for corner in rest:gmatch('%S+') do
      local p, t, n = corner:match('^(-?%d+)/?(-?%d*)/?(-?%d*)$')
      p, t, n = math.tointeger(tonumber(p)), math.tointeger(tonumber(t)), math.tointeger(tonumber(n))
      if p and p < 0 then p = #points + 1 + p end    -- counted from the end
      if t and t < 0 then t = #uvs + 1 + t end
      if n and n < 0 then n = #normals + 1 + n end
      if not points[p] then error('a face uses a point that is not there: ' .. corner, 0) end
      corners[#corners + 1] = { p, t or 0, n or 0 }
    end
    if #corners < 3 then return end
    if most and #part.points + #corners > most then use(part.name, true) end
    local flat
    if not normals[corners[1][3]] then    -- the file has none: the face looks flat
      local a, b, c = points[corners[1][1]], points[corners[2][1]], points[corners[3][1]]
      local x1, y1, z1, x2, y2, z2 = b[1] - a[1], b[2] - a[2], b[3] - a[3], c[1] - a[1], c[2] - a[2], c[3] - a[3]
      local x, y, z = y1 * z2 - z1 * y2, z1 * x2 - x1 * z2, x1 * y2 - y1 * x2
      local long = -math.sqrt(x * x + y * y + z * z)   -- negative as convert() has made a mirror image of it
      if long == 0 then return end
      flat = { x / long, y / long, z / long }
      part.faces = (part.faces or 0) + 1
    end
    local index = {}
    for i, c in ipairs(corners) do
      local n = normals[c[3]]
      index[i] = vertex(c[1] .. '/' .. c[2] .. '/' .. (flat and 'f' .. part.faces or c[3]), c[1], c[2], flat or n or { 0, 0, 1 })
    end
    for i = 2, #index - 1 do
      local t = part.triangles
      t[#t + 1], t[#t + 2], t[#t + 3] = index[1], index[i], index[i + 1]
    end
  end

  local low, high = { math.huge, math.huge, math.huge }, { -math.huge, -math.huge, -math.huge }
  for line in each do
    local word, rest = line:match('^%s*(%S+)%s+(.-)%s*$')
    if word == 'v' or word == 'vn' then
      local x, y, z = rest:match('(%S+)%s+(%S+)%s+(%S+)')
      local p = convert(tonumber(x), tonumber(y), tonumber(z))
      if word == 'vn' then normals[#normals + 1] = p else
        points[#points + 1] = p
        for i = 1, 3 do low[i], high[i] = math.min(low[i], p[i]), math.max(high[i], p[i]) end
      end
    elseif word == 'vt' then
      local u, v = rest:match('(%S+)%s*(%S*)')
      uvs[#uvs + 1] = { tonumber(u), tonumber(v) or 0 }
    elseif word == 'f' then face(rest)
    elseif word == 'usemtl' then use(rest)
    elseif word == 'mtllib' then readMaterials(file:match('^.*/') .. rest, materials)
    end
  end

  local model = { parts = {}, size = { high[1] - low[1], high[2] - low[2], high[3] - low[3] }, low = low }
  for _, p in ipairs(parts) do
    if #p.triangles > 0 then
      local material = materials[p.name] or {}
      p.picture, p.colour, p.seen = material.picture, material.colour, nil
      model.parts[#model.parts + 1] = p
    end
  end
  if #model.parts == 0 then return nil, 'there are no faces in ' .. file end
  return model
end
