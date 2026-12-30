-- The part of particles.lua for Unity: one mesh for all particles of an effect, changed in each frame.

local by = { corners = '<ffffffffffff' }
local Object, GameObject, Shader = Lens.class('UnityEngine.Object'), Lens.class('UnityEngine.GameObject'), Lens.class('UnityEngine.Shader')
local Camera, Time = Lens.class('UnityEngine.Camera'), Lens.class('UnityEngine.Time')
local Texture2D, Mesh = Lens.class('UnityEngine.Texture2D'), Lens.class('UnityEngine.Mesh')

-- The first that the game has. Those of the first list add light, the others cover what is behind.
local glowing = { 'Legacy Shaders/Particles/Additive', 'Particles/Additive', 'Mobile/Particles/Additive', 'Legacy Shaders/Particles/Additive (Soft)' }
local plain = { 'Sprites/Default', 'Legacy Shaders/Particles/Alpha Blended', 'Particles/Alpha Blended', 'Mobile/Particles/Alpha Blended', 'UI/Default' }

local function shader(glow)
  for _, list in ipairs(glow and { glowing, plain } or { plain }) do
    for _, name in ipairs(list) do
      local ok, found = pcall(function() return Shader.Find(name) end)
      if ok and found then return found end
    end
  end
end

function by.clock() return Time.time end
function by.placeOf(object)
  local p = object.transform.position
  return { p.x, p.y, p.z }
end

local camera
local function eye()
  if not (camera and pcall(function() return camera.name end)) then camera = Camera.main or Lens.instances(Camera)[1] end
  return camera
end

-- Some cameras show only some layers: then one of those.
local function seen(layer)
  local mask = eye().cullingMask
  if mask & (1 << layer) ~= 0 then return layer end
  for i = 0, 31 do
    if mask & (1 << i) ~= 0 then return i end
  end
  return layer
end

function by.facing()
  local camera = eye()
  local r, u = camera.transform.right, camera.transform.up
  return { r.x, r.y, r.z }, { u.x, u.y, u.z }
end

function by.make(bytes, at, shades, o)
  local look = shader(o.glow)
  if not look then return nil, 'the game has none of the shaders that this could use' end
  local made = {}
  local function new(thing) made[#made + 1] = thing return thing end
  local show = {}
  function show.remove()
    for _, thing in ipairs(made) do pcall(function() Object['Destroy(Object)'](thing) end) end
  end
  local ok, problem = pcall(function()
    local texture = new(Texture2D(2, 2))
    if not Lens.class('UnityEngine.ImageConversion').LoadImage(texture, bytes) then error('cannot read the picture', 0) end
    pcall(function() texture.wrapMode = 1 end)   -- 1: does not begin again at its edge
    local material = new(Lens.class('UnityEngine.Material')(look))
    material.mainTexture = texture
    local object = new(GameObject('LudoLens particles'))
    object.transform.position = at
    pcall(function()
      local ok, layer = pcall(function() return o.on.gameObject.layer end)
      object.layer = seen(ok and layer or 0)
    end)
    local function add(class) return object['AddComponent(Type)'](object, Lens.typeof(Lens.class('UnityEngine.' .. class))) end

    local mesh = new(Mesh())
    pcall(function() mesh:MarkDynamic() end)
    local uvs, faces = {}, {}
    for i = 0, o.most - 1 do
      uvs[i + 1] = string.pack('<ffffffff', 0, 0, 1, 0, 1, 1, 0, 1)
      faces[i + 1] = string.pack('<i4i4i4i4i4i4', i * 4, i * 4 + 2, i * 4 + 1, i * 4, i * 4 + 3, i * 4 + 2)
    end
    mesh.vertices = string.rep('\0', o.most * 48)
    mesh.uv = table.concat(uvs)
    mesh.triangles = table.concat(faces)
    pcall(function() mesh.bounds = { m_Center = { x = 0, y = 0, z = 0 }, m_Extents = { x = 1000, y = 1000, z = 1000 } } end)   -- never too far aside to be drawn
    add('MeshFilter').sharedMesh = mesh
    local renderer = add('MeshRenderer')
    renderer.sharedMaterial = material
    pcall(function() if eye().orthographic then renderer.sortingOrder = 30000 end end)   -- 2D: this decides what is in front, not the distance
    pcall(function() renderer.shadowCastingMode, renderer.receiveShadows = 0, false end)

    local colours = {}
    for i, c in ipairs(shades) do colours[i] = string.rep(string.pack('<ffff', c[1], c[2], c[3], c[4]), 4) end
    function show.draw(corners)
      local points, tints, count = {}, {}, 0
      for i, group in ipairs(corners) do
        points[i], tints[i], count = table.concat(group), colours[i]:rep(#group), count + #group
      end
      points[#points + 1], tints[#tints + 1] = string.rep('\0', (o.most - count) * 48), string.rep('\0', (o.most - count) * 64)
      mesh.vertices = table.concat(points)
      mesh.colors = table.concat(tints)
    end
  end)
  if not ok then show.remove() return nil, problem end
  return show
end

return by
