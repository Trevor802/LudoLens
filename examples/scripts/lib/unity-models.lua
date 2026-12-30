-- local models = require('unity-models'): puts GLB and OBJ files into the scene, with materials made from those of the game.
-- local made, player = models.make(file, at, size, turn, renderer) makes one, models.take(made) removes it again.
-- player is nil if nothing moves; player:play('Walk') changes the animation, see model-animation.lua.
-- made.object is what physics moves if the model is 'loose', made.layer the layer of its shapes for collisions. In games that
-- do not tell which layers collide, it takes half a second to find one: until then, made.layer is nil and the model does not fall.

local Object = Lens.class('UnityEngine.Object')
local GameObject = Lens.class('UnityEngine.GameObject')
local Texture2D = Lens.class('UnityEngine.Texture2D')
local readModel = require('model-files')
local textures = require('unity-textures')
local animate, shapes = require('model-animation'), require('model-shapes')
local models = {}

-- Games leave out what they do not use themselves, so a few things below may be missing.
local function try(f, ...)
  local ok, result = pcall(f, ...)
  if ok then return result end
end

local function add(object, class)
  return object['AddComponent(Type)'](object, Lens.typeof(Lens.class(class)))
end

function models.take(made)
  made.taken = true
  if made.trying then models.take(made.trying) end
  for i = #made, 1, -1 do pcall(function() Object['Destroy(Object)'](made[i]) end) end   -- it may be gone by now
end

local function loadPicture(part, made)
  local bytes = part.image
  if part.picture then
    local f = io.open(part.picture, 'rb')
    bytes = f and f:read('a')
    if f then f:close() end
  end
  if not bytes then return end
  local texture = Texture2D(2, 2)   -- takes the size of the picture
  made[#made + 1] = texture
  if Lens.class('UnityEngine.ImageConversion').LoadImage(texture, bytes) then return texture end   -- a text can be an array of bytes
  print('cannot read the picture of ' .. part.name)
end

local function makeMaterial(part, like, property, made)
  local material = Object['Instantiate(Object)'](like)   -- a copy
  made[#made + 1] = material
  local guess, all = textures(material)
  local name = property or guess
  local picture = loadPicture(part, made)
  if not picture and part.colour then   -- a picture of one pixel; not every shader has a colour
    picture = Texture2D(1, 1)
    made[#made + 1] = picture
    local c = part.colour
    picture:SetPixel(0, 0, { c[1], c[2], c[3], 1 })
    picture:Apply()
  end
  if picture and name then
    material['SetTexture(String,Texture)'](material, name, picture)
    for _, other in ipairs(all) do   -- the bumps of the other object do not fit; the rest may be needed for the light
      local bumps = other:lower():find('normal') or other:lower():find('bump')
      if bumps and other ~= name then try(function() material['SetTexture(String,Texture)'](material, other, nil) end) end
    end
  elseif picture then print(tostring(material) .. ' has no texture that could be replaced; use the material of an object that has one') end
  return material
end

local function makeMesh(part, made)
  local mesh = Lens.class('UnityEngine.Mesh')()
  made[#made + 1] = mesh
  mesh.vertices = part.points   -- bytes; first, as Unity ignores normals and uvs that are not as many as the points
  mesh.normals = part.normals
  mesh.uv = part.uvs
  mesh.triangles = part.triangles
  if part.skin then
    mesh.boneWeights = part.bones   -- bytes, too
    mesh.bindposes = part.skin.binds
  end
  try(function() mesh:RecalculateBounds() end)
  return mesh
end

-- An empty object for each node of the model, inside each other as in the file. Returns their transforms.
local function makeNodes(data, root, made)
  local transforms = {}
  for i, node in ipairs(data.nodes) do
    local object = GameObject(node.name)
    made[#made + 1] = object
    local transform = object.transform
    transform.parent = transforms[node.parent] or root
    transform.localPosition, transform.localRotation, transform.localScale = node.translation, node.rotation, node.scale
    transforms[i] = transform
  end
  return transforms
end

local function layerOf(thing)
  return try(function() return thing.gameObject.layer end)
end

-- Games made in 2D have physics of their own, which know nothing of shapes in 3D.
local function isFlat(ground)
  if ground and type(ground) ~= 'number' then return tostring(Lens.classof(ground)):find('2D') ~= nil end
  local function count(class) return #(try(function() return Lens.instances(Lens.class(class)) end) or {}) end
  return count('UnityEngine.Collider2D') > count('UnityEngine.Collider')
end

-- In many games, things of some layers pass through each other. Looks for one that lands on the ground. If the game leaves
-- out the function that tells, this returns nil and the order in which to try them; see tryLayers.
local function looseLayer(ground, like, flat)
  if type(ground) == 'number' then return ground end
  local floor = ground and layerOf(ground) or like
  local ignores = try(function() return Lens.class(flat and 'UnityEngine.Physics2D' or 'UnityEngine.Physics').GetIgnoreLayerCollision end)
  local moving, order = {}, {}   -- the layers of what already falls here, the most frequent first
  for _, body in ipairs(try(function() return Lens.instances(Lens.class(flat and 'UnityEngine.Rigidbody2D' or 'UnityEngine.Rigidbody')) end) or {}) do
    local layer = try(function() return body.isKinematic end) ~= true and layerOf(body)
    if layer then
      if not moving[layer] then order[#order + 1] = layer end
      moving[layer] = (moving[layer] or 0) + 1
    end
  end
  table.sort(order, function(a, b) if moving[a] ~= moving[b] then return moving[a] > moving[b] end return a < b end)
  table.insert(order, 1, 0)
  table.insert(order, 1, like)
  for i = 0, 31 do order[#order + 1] = i end
  if not ignores then return nil, order, floor end
  -- One that also meets most of what moves here, or the player would walk through it.
  local best, most = floor, -1
  for _, layer in ipairs(order) do
    if try(ignores, layer, floor) == false then
      local meets = 0
      for other, count in pairs(moving) do if try(ignores, layer, other) == false then meets = meets + count end end
      if meets > most then best, most = layer, meets end
    end
  end
  return best
end

-- What makes shapes slide and bounce, or nil if nothing is asked for. Engines work out the friction from both things that
-- touch, so this one says that its own counts: the lower of the two if it is lower than that of the ground, or else the higher.
local function makeSurface(wants, ground, flat, made)
  if not wants.friction and not wants.bounce then return end
  local material
  -- The second is its name before Unity 6, which still has it, but what it makes there does not work.
  for _, name in ipairs(flat and { 'PhysicsMaterial2D' } or { 'PhysicsMaterial', 'PhysicMaterial' }) do
    material = material or try(function() return Lens.class('UnityEngine.' .. name)() end)
  end
  if not material then print('this game was built without what sets friction and bounce') return end
  made[#made + 1] = material
  local function set(name, value) return pcall(function() material[name] = value end) end
  local complete = true
  if wants.friction then
    -- Without a material, ground has the friction that the game chose for everything. In 3D, a new one begins with that.
    local want, known = wants.friction, ground and type(ground) ~= 'number'
    local below = known and (try(function() return ground.sharedMaterial.dynamicFriction end) or try(function() return ground.friction end))
      or try(function() return material.dynamicFriction end) or 0.4
    if flat then
      local chosen = set('frictionCombine', want < below and 3 or 4)
      complete = set('friction', chosen and want or below > 0 and want * want / below or want)   -- older versions take the root of both, multiplied
    else
      complete = set('dynamicFriction', want) and set('staticFriction', want)
      set('frictionCombine', want < below and 2 or 3)
    end
  else
    -- a new one has a friction of its own, which nobody asked for
    local usual = ground and type(ground) ~= 'number' and try(function() return ground.sharedMaterial end)
    if usual then
      if flat then set('friction', try(function() return usual.friction end)) else
        set('dynamicFriction', try(function() return usual.dynamicFriction end))
        set('staticFriction', try(function() return usual.staticFriction end))
      end
    end
  end
  if wants.bounce then
    complete = set('bounciness', wants.bounce) and complete
    set('bounceCombine', flat and 4 or 3)   -- the higher one; ground hardly ever bounces
  end
  if not complete then print('this game was built without some of what sets friction and bounce') end
  return material
end

local function cover(collider, surface)
  if surface and not pcall(function() collider.sharedMaterial = surface end) and not pcall(function() collider.material = surface end) then
    print('this game was built without what sets friction and bounce')
  end
end

-- Shapes without dents on an object that is not turned, as those in 2D would not work otherwise.
local function addShape(object, points, flat, made, surface)
  if flat then
    local collider = add(object, 'UnityEngine.PolygonCollider2D')
    collider.points = shapes.outline(points)
    return cover(collider, surface)
  end
  local collider = add(object, 'UnityEngine.MeshCollider')
  local mesh, triangles = Lens.class('UnityEngine.Mesh')(), {}
  made[#made + 1] = mesh
  for i = 1, #points - 2 do table.move({ 0, i, i + 1 }, 1, 3, #triangles + 1, triangles) end   -- the engine makes its own from the points
  mesh.vertices = points
  mesh.triangles = triangles
  collider.convex = true
  collider.sharedMesh = mesh
  cover(collider, surface)
end

-- Lets a small box of each layer fall onto one of the layer `floor`, far away from the level, and looks which ones stay on it.
-- Then calls done(layer) with the first of `order` that does. take(made) ends it, too.
local landing, tries = { [true] = {}, [false] = {} }, 0   -- what was found, in 2D and in 3D
local function tryLayers(order, floor, flat, made, done)
  local function choose(lands)
    for _, layer in ipairs(order) do if lands[layer] then return done(layer) end end
    print('nothing lands on layer ' .. floor .. ' here')
    done(floor)
  end
  if landing[flat][floor] then return choose(landing[flat][floor]) end
  local boxes, start, waited = {}, 20000, 0
  made.trying = {}
  tries = tries + 1
  local function box(layer, x, y, falls)
    local object, points = GameObject('trying layers'), {}
    made.trying[#made.trying + 1] = object
    object.layer = layer
    object.transform.position = { x, y, flat and 0 or tries * 5 }
    for _, a in ipairs { -0.5, 0.5 } do for _, b in ipairs { -0.5, 0.5 } do for _, c in ipairs { -0.5, 0.5 } do points[#points + 1] = { a, b, c } end end end
    addShape(object, points, flat, made.trying)
    if falls then add(object, flat and 'UnityEngine.Rigidbody2D' or 'UnityEngine.Rigidbody') end
    return object.transform
  end
  local x = flat and tries * 200 or 0
  for layer = 0, 31 do
    box(floor, x + layer * 5, start)
    boxes[layer] = box(layer, x + layer * 5, start + 1.05, true)
  end
  boxes[32] = box(0, x + 160, start + 1.05, true)   -- nothing below: tells whether time goes on
  local timer = createTimer()
  timer.Interval = 100
  timer.OnTimer = function()
    local ok, problem = pcall(function()
      local function fallen(i) return start + 1.05 - boxes[i].position.y end
      if fallen(32) < 1 then return end
      waited = waited + 1
      if waited < 2 then return end
      timer.destroy()
      local lands = {}
      for layer = 0, 31 do lands[layer] = fallen(layer) < 0.5 end
      landing[flat][floor] = lands
      models.take(made.trying)
      made.trying = nil
      choose(lands)
    end)
    if not ok then   -- taken away meanwhile, or another level
      timer.destroy()
      if made.trying then models.take(made.trying) made.trying = nil end
      if not made.taken then print('the model cannot fall: ' .. tostring(problem)) end
    end
  end
end

local function clock()
  return try(function() return Lens.class('UnityEngine.Time').time end) or os.clock()
end

-- Puts a model into the scene. Returns a list for take(), and what plays its animations; or nil. `like` is the renderer whose material it gets, `turn` in
-- degrees, `property` the texture of the material that gets the picture; nil: guess. `animation` is a name or number;
-- nil: the first one; false: the model stands still. `body`: 'still', one can stand on it and nothing moves it (or nil);
-- 'loose', it falls and can be pushed; 'none', everything passes through it. `ground` is a collider that a loose model should
-- land on, or the number of the layer to use; nil: guess.
-- `body` can also be a table: { 'loose', weight = 20, friction = 0.8, bounce = 0.3 }. The weight is in kilograms, though some games
-- count otherwise; friction 0 is like ice, 1 like rubber; bounce goes from 0 to 1, where it nearly comes back up all the way.
-- What is left out is as the game has it. Only what is loose has a weight.
function models.make(file, at, size, turn, like, property, animation, body, ground)
  local asked, wants = body, nil
  body, wants = shapes.body(body)
  if not body then return print(wants) end
  -- A mesh can have 65535 points; more need a setting that many games lack.
  -- The axes make a mirror image, so the faces have to be turned round.
  local options = { convert = function(x, y, z) return { -x, y, z } end, flip = true, most = 65535, animate = animation ~= false and 'bones' or nil }
  local data, problem = readModel(file, options)
  if not data then return print(problem) end
  local made, materials, points, half, player = {}, {}, 0, math.rad(turn) / 2, nil
  local flat = body ~= 'none' and isFlat(ground)
  local surface = body ~= 'none' and makeSurface(wants, ground, flat, made) or nil
  local character = false
  for _, part in ipairs(data.parts) do character = character or part.skin ~= nil end
  at = { at.x or at[1], at.y or at[2], at.z or at[3] }
  if body == 'loose' then at[2] = at[2] + math.max(0, -data.low[2] * size) + 0.02 end   -- or it would jump out of the ground

  -- An object that has the shapes and carries the rest.
  local function makeBody()
    local object = GameObject(file:match('[^/]*$') .. ' body')
    made[#made + 1] = object
    object.transform.position = at
    made.object = object
    local order, floor
    if body == 'loose' then made.layer, order, floor = looseLayer(ground, like.gameObject.layer, flat)
    else made.layer = type(ground) == 'number' and ground or ground and layerOf(ground) or like.gameObject.layer end
    if made.layer then object.layer = made.layer end
    local all = {}
    if body == 'loose' and character then all = { shapes.pointsOf(shapes.capsule(data, 2)) }
    else
      if body == 'loose' or flat then all = shapes.hulls(data, 'f', 0.02 / size) end
      if character then all[#all + 1] = shapes.pointsOf(shapes.capsule(data, 2)) end
    end
    local sin, cos = math.sin(half * 2) * size, math.cos(half * 2) * size
    for _, list in ipairs(all) do
      for i, p in ipairs(list) do list[i] = { p[1] * cos + p[3] * sin, p[2] * size, p[3] * cos - p[1] * sin } end
      addShape(object, list, flat, made, surface)
    end
    if body ~= 'loose' then return object.transform end
    local function letFall()
      local moves = add(object, flat and 'UnityEngine.Rigidbody2D' or 'UnityEngine.Rigidbody')
      if wants.weight then moves.mass = wants.weight end
      if character then   -- stays upright
        if flat then moves.freezeRotation = true else moves.constraints = 112 end
      end
      try(function() moves.collisionDetectionMode = flat and 1 or 2 end)   -- or it may fall through thin things
    end
    if made.layer then letFall()
    else
      tryLayers(order, floor, flat, made, function(layer)
        made.layer, object.layer = layer, layer
        letFall()
      end)
    end
    return object.transform
  end
  local function place(transform)
    transform.position = at
    transform.rotation = { 0, math.sin(half), 0, math.cos(half) }
    transform.localScale = { size, size, size }
  end
  local function build()
    local root, transforms, grows
    local carrier = body ~= 'none' and (body == 'loose' or flat or character) and makeBody() or nil
    if data.nodes then
      local object = GameObject(file:match('[^/]*$'))
      made[#made + 1] = object
      root = object.transform
      place(root)
      if carrier then root.parent = carrier end
      transforms = makeNodes(data, root, made)
      for _, a in ipairs(data.animations) do for _, channel in ipairs(a.channels) do grows = grows or channel.kind == 'scale' end end
    end
    -- An object for each material. One could have them all, but again not in every game.
    for _, part in ipairs(data.parts) do
      local object = GameObject(file:match('[^/]*$'))
      made[#made + 1] = object
      object.layer = like.gameObject.layer   -- cameras and lights may leave out some layers
      local mesh = makeMesh(part, made)
      materials[part.key] = materials[part.key] or makeMaterial(part, like.sharedMaterial, property, made)
      if part.skin then
        local renderer, bones = add(object, 'UnityEngine.SkinnedMeshRenderer'), {}
        for i, node in ipairs(part.skin.nodes) do bones[i] = transforms[node] end
        renderer.bones = bones
        renderer.sharedMesh = mesh
        renderer.sharedMaterial = materials[part.key]
        try(function() renderer.updateWhenOffscreen = true end)   -- or it disappears when it moves away from where it was
      else
        add(object, 'UnityEngine.MeshFilter').sharedMesh = mesh
        add(object, 'UnityEngine.MeshRenderer').sharedMaterial = materials[part.key]
        -- The shape for collisions would have to be made anew whenever its size changes.
        if body == 'still' and not flat and not grows then
          try(function()
            local collider = add(object, 'UnityEngine.MeshCollider')
            collider.sharedMesh = mesh
            cover(collider, surface)
          end)
        end
      end
      if root then
        local transform = object.transform
        transform.parent = transforms[part.node] or root
        transform.localPosition, transform.localRotation, transform.localScale = { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 }
      else
        place(object.transform)
        if carrier then object.transform.parent = carrier end
      end
      points = points + part.count
    end
    if root and #data.animations > 0 then
      player = animate(data, function(i, node, changed)
        local transform = transforms[i]
        if changed.translation then transform.localPosition = node.translation end
        if changed.rotation then transform.localRotation = node.rotation end
        if changed.scale then transform.localScale = node.scale end
      end, clock)
      if not player:play(animation) then print('there is no animation ' .. tostring(animation)) end
      print('animations: ' .. table.concat(player.names, ', '))
    end
  end
  local ok, why = pcall(build)
  if not ok then
    if player then player:stop() end
    models.take(made)
    if not data.nodes then return print(why) end
    print('this game cannot move it: ' .. tostring(why))   -- it lacks something
    return models.make(file, at, size, turn, like, property, false, asked, ground)
  end
  local s = data.size
  print(('%s: %d points, %d parts, %.2f x %.2f x %.2f'):format(file:match('[^/]*$'), points, #data.parts, s[1] * size, s[2] * size, s[3] * size))
  return made, player
end

-- Whether something has a material that a model can use.
function models.isMesh(renderer)
  return tostring(Lens.classof(renderer)):find('MeshRenderer') and renderer.sharedMaterial ~= nil
end

-- Where a model that the mouse puts at `hit` belongs: the point and the collider to land on. In 2D, ground is often a mere
-- line, and what is found below it is a zone with a depth and a layer of its own; then this looks for the ground beneath.
function models.groundOf(hit, height)
  local zone = tostring(Lens.classof(hit.component)):find('2D') and try(function() return hit.component.isTrigger end)
  local found = zone and try(function()
    return Lens.class('UnityEngine.Physics2D')['RaycastAll(Vector2,Vector2)']({ hit.point.x, hit.point.y + height }, { 0, -1 })
  end)
  local colliders = {}   -- a hit has only the number of what it met, or in old versions the collider itself
  for _, c in ipairs(found and Lens.instances(Lens.class('UnityEngine.Collider2D')) or {}) do colliders[c:GetInstanceID()] = c end
  for _, h in pairs(found or {}) do   -- from top to bottom
    local collider = type(h.m_Collider) == 'number' and colliders[h.m_Collider] or h.m_Collider
    if type(collider) == 'number' then collider = nil end
    local body = collider and try(function() return collider.attachedRigidbody end)
    if collider and not collider.isTrigger and not (body and body.bodyType == 0) then   -- 0: it moves itself
      return { x = h.m_Point.x, y = h.m_Point.y, z = collider.transform.position.z }, collider
    end
  end
  return hit.point, hit.component
end

-- The renderer of what is hit, which may be on an object below or above the one with the shape for collisions.
function models.rendererOf(hit)
  local here, above = hit.object.transform, nil
  for _, renderer in ipairs(Lens.instances(Lens.class('UnityEngine.Renderer'))) do
    if models.isMesh(renderer) then
      if renderer.transform:IsChildOf(here) then return renderer end
      if here:IsChildOf(renderer.transform) then above = renderer end
    end
  end
  return above
end

function models.rendererNamed(name)
  for _, renderer in ipairs(Lens.instances(Lens.class('UnityEngine.Renderer'))) do
    if models.isMesh(renderer) and renderer.gameObject.name == name then return renderer end
  end
end

return models
