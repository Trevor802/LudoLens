-- local models = require('unreal-models'): puts GLB and OBJ files into the level, with materials made from those of the game.
-- local actor, player = models.make(file, at, size, turn, near, material) makes one, models.take(actor) removes it again.
-- player is nil if nothing moves; player:play('Open') changes the animation, see model-animation.lua.
-- Characters move too in games made with Unreal 4.26, 4.27, 5.3 and 5.4: unreal-characters.lua makes them. In others they stand still.

local Rendering = Lens.class('Engine.KismetRenderingLibrary')
local System = Lens.class('Engine.KismetSystemLibrary')
local Statics = Lens.class('Engine.GameplayStatics')
local readModel = require('model-files')
local colourTexture = require('unreal-textures')
local animate, png = require('model-animation'), require('png')
local shapes = require('model-shapes')
local characters, actorsByName = require('unreal-characters'), require('unreal-actors')
local models = {}
local carriers = {}   -- by character: the actor that falls and carries it

-- Version 5 of the engine has vectors of doubles, older ones of floats, which cannot hold a third as exactly.
local real = Lens.class('Engine.KismetMathLibrary').MakeVector(1 / 3, 0, 0).X == 1 / 3 and 'd' or 'f'

local function find(class)
  local ok, found = pcall(Lens.class, class)
  if ok then return found end
end

-- Newer versions of the engine want one more argument at the end: how to combine the scale (1: multiply).
local function call(name, ...)
  local arguments = table.pack(...)
  local ok, result = pcall(Statics[name], ...)
  if not ok then
    arguments[arguments.n + 1] = 1
    ok, result = pcall(Statics[name], table.unpack(arguments, 1, arguments.n + 1))
  end
  if not ok then error(result, 0) end
  return result
end

local function spawn(class, near, at, turn)
  local transform = near:GetTransform()   -- of any actor, to get a value of the right kind
  local half = math.rad(turn) / 2
  transform.Translation = { X = at[1], Y = at[2], Z = at[3] }   -- centimetres
  transform.Rotation = { X = 0, Y = 0, Z = math.sin(half), W = math.cos(half) }
  transform.Scale3D = { X = 1, Y = 1, Z = 1 }
  local actor = call('BeginDeferredActorSpawnFromClass', near, Lens.typeof(class), transform, 1, nil)
  if not actor then error('the game did not spawn the actor', 0) end
  call('FinishSpawningActor', actor, transform)
  return actor, transform
end

local function profile(component, name)
  if not pcall(function() component:SetCollisionProfileName(name, true) end) then component:SetCollisionProfileName(name) end   -- older versions
end

-- What makes a component slide and bounce. Engines work out the friction from both things that touch, so this one says that
-- its own counts: the lower of the two if it is lower than what is usual, or else the higher.
local function makeSurface(component, wants)
  if not wants.friction and not wants.bounce then return end
  local class = find('PhysicsCore.PhysicalMaterial') or find('Engine.PhysicalMaterial')   -- it has moved
  if not class then return print('this game has nothing that sets friction and bounce') end
  local material = Statics.SpawnObject(Lens.typeof(class), component)
  if wants.friction then
    material.Friction = wants.friction
    pcall(function() material.StaticFriction = wants.friction end)   -- newer versions
    material.bOverrideFrictionCombineMode = true
    material.FrictionCombineMode = wants.friction < 0.7 and 1 or 3   -- 0.7 is usual; 1: the lower, 3: the higher
  end
  if wants.bounce then
    material.Restitution = wants.bounce
    material.bOverrideRestitutionCombineMode = true
    material.RestitutionCombineMode = wants.bounce < 0.3 and 1 or 3   -- 0.3 is usual
  end
  return material
end

local function cover(component, wants)
  local surface = makeSurface(component, wants)
  if surface then component:SetPhysMaterialOverride(surface) end
end

-- The same for shapes made of triangles. Before version 5, the engine asks what they look like for how they feel, too, so
-- each part needs a material of its own that nothing else in the game uses.
local function coverTriangles(where, wants, like)
  local surface = makeSurface(where[1][1], wants)
  if not surface then return end
  for _, w in ipairs(where) do
    local component, slot = w[1], w[2]
    local look = component:GetMaterial(slot)
    if look and look == like then look = characters.copy(component, slot, like) end
    pcall(function() look.PhysMaterial = surface end)
  end
  for _, w in ipairs(where) do w[1]:SetPhysMaterialOverride(surface) end
end

local function letFall(component, wants)
  profile(component, 'PhysicsActor')
  component:SetCollisionEnabled(3)   -- 3: for physics, and for what looks for things in the way
  component:SetSimulatePhysics(true)
  if wants.weight then component:SetMassOverrideInKg('None', wants.weight, true) end
  if not component:IsSimulatingPhysics('None') then print('the engine does not let this model fall') end
end

-- A component that shows meshes made while the game runs. It belongs to a plugin that comes with the engine, but not
-- with every game.
local function buildProcedural(Component, data, near, at, turn, body, wants)
  local actor, transform = spawn(Lens.class('Engine.Actor'), near, at, turn)
  local root = actor:AddComponentByClass(Lens.typeof(Component), false, transform, false)
  local components, places, slots, where = {}, {}, {}, {}
  local function put(transform, node)
    local t, r, s = node.translation, node.rotation, node.scale
    transform.Translation, transform.Rotation, transform.Scale3D = { X = t[1], Y = t[2], Z = t[3] }, { X = r[1], Y = r[2], Z = r[3], W = r[4] }, { X = s[1], Y = s[2], Z = s[3] }
    return transform
  end
  for i, node in ipairs(data.nodes or {}) do   -- a component for each node, inside each other as in the file
    places[i] = put(near:GetTransform(), node)
    components[i] = actor:AddComponentByClass(Lens.typeof(Component), false, places[i], false)
    if node.parent then components[i]:K2_AttachToComponent(components[node.parent], 'None', 0, 0, 0, false) end   -- 0: keeps what is said above
    components[i]:K2_SetRelativeTransform(places[i], false, true)
  end
  for i, part in ipairs(data.parts) do
    local node = part.node or 0
    local slot = slots[node] or 0
    slots[node] = slot + 1
    where[i] = { components[node] or root, slot }
    where[i][1]:CreateMeshSection(slot, part.points, part.triangles, part.normals, part.uvs, {}, {}, body ~= 'none')
  end
  if body ~= 'still' then
    for _, component in ipairs(components) do component:SetCollisionEnabled(0) end
    root:SetCollisionEnabled(0)
  end
  if body == 'loose' then
    root.bUseComplexAsSimpleCollision = false   -- the engine cannot move shapes with dents; the triangles are still what the mouse finds
    for _, points in ipairs(shapes.hulls(data, real, 1)) do root:AddCollisionConvexMesh(points) end
    cover(root, wants)
    letFall(root, wants)
  end
  local player = data.nodes and #data.animations > 0 and animate(data, function(i, node)
    components[i]:K2_SetRelativeTransform(put(places[i], node), false, true)
  end, function() return Statics.GetTimeSeconds(actor) end)
  return actor, where, player or nil
end

-- The engine has a material for 3D widgets that shows any picture, but without light.
local function plainMaterial()
  local path = '/Engine/EngineMaterials/Widget3DPassThrough_Opaque.Widget3DPassThrough_Opaque'
  return System.LoadAsset_Blocking(path) or error('the game does not have ' .. path, 0)
end

-- An ordinary mesh, built triangle by triangle. There is no function to give it normals, so light would leave it black.
local function buildStatic(data, near, at, turn, body, wants)
  local StaticMesh = Lens.class('Engine.StaticMesh')
  local actor = spawn(Lens.class('Engine.StaticMeshActor'), near, at, turn)
  local mesh = Statics.SpawnObject(Lens.typeof(StaticMesh), actor)
  local description = StaticMesh.CreateStaticMeshDescription(mesh)
  for _, part in ipairs(data.parts) do
    local group, corners = description:CreatePolygonGroup(), {}
    description:SetPolygonGroupMaterialSlotName(group, mesh:AddMaterial(plainMaterial()))   -- a new slot each time
    local three, two = '<' .. real:rep(3), '<' .. real:rep(2)
    for i = 1, part.count do
      local x, y, z = string.unpack(three, part.points, (i - 1) * string.packsize(three) + 1)
      local u, v = string.unpack(two, part.uvs, (i - 1) * string.packsize(two) + 1)
      local vertex = description:CreateVertex()
      description:SetVertexPosition(vertex, { x, y, z })
      corners[i] = description:CreateVertexInstance(vertex)
      description:SetVertexInstanceUV(corners[i], { u, v }, 0)
    end
    for k = 1, #part.triangles, 12 do
      local a, b, c = string.unpack('<i4i4i4', part.triangles, k)
      description:CreateTriangle(group, { corners[a + 1], corners[b + 1], corners[c + 1] })
    end
  end
  if not pcall(function() mesh:BuildFromStaticMeshDescriptions({ description }, true) end) then
    mesh:BuildFromStaticMeshDescriptions({ description }, true, true)   -- version 5 wants to know whether to do it fast, too
  end
  local component = actor.StaticMeshComponent
  component:SetMobility(2)   -- others cannot get a new mesh
  mesh.BodySetup.CollisionTraceFlag = 2   -- 2: the box is also what the mouse finds, as there are no triangles to look for
  component:SetStaticMesh(mesh)   -- its shape for collisions is a box
  if body ~= 'none' then cover(component, wants) end
  if body == 'none' then component:SetCollisionEnabled(0) elseif body == 'loose' then letFall(component, wants) end
  local where = {}
  for i in ipairs(data.parts) do where[i] = { component, i - 1 } end
  return actor, where
end

-- `made`: what this model has so far. Many parts may share a picture, and a large one takes a lot of the graphics card's memory.
local function loadPicture(component, part, made)
  local picture = made[part.picture or part.image or false]
  if picture then return picture end
  if part.picture then picture = Rendering.ImportFileAsTexture2D(component, part.picture)
  elseif part.image then picture = Rendering.ImportBufferAsTexture2D(component, part.image)   -- a text can be an array of bytes
  else return end
  if not picture then print('cannot read the picture of ' .. part.name) return end
  made[part.picture or part.image] = picture
  return picture
end

-- A picture with nothing but one colour. Not a BMP file: Unreal 4.27 does not read those.
local function plainPicture(component, colour)
  local function byte(x) return math.floor(math.max(0, math.min(1, x)) * 255 + 0.5) end
  local r, g, b = byte(colour[1]), byte(colour[2]), byte(colour[3])
  return Rendering.ImportBufferAsTexture2D(component, png(4, 4, function() return r, g, b end))
end

-- Gives one part its material. `lit`: the mesh has normals; `bones`: it has bones, which only some materials can be used for.
local function dress(component, slot, part, like, made, parameter, lit, bones)
  local picture = loadPicture(component, part, made)
  if bones and not picture and part.colour then picture = plainPicture(component, part.colour) end
  local colour = part.linear and { part.linear[1], part.linear[2], part.linear[3], 1 }
  if not picture and colour and lit then
    local shape = System.LoadAsset_Blocking('/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial')   -- not in every game
    if shape then return component:CreateDynamicMaterialInstance(slot, shape, 'None'):SetVectorParameterValue('Color', colour) end
  end
  if lit and like then
    component:SetMaterial(slot, like)
    if not picture then return end   -- looks like the other object
    local material = characters.copy(component, slot, like)
    local guess, all = colourTexture(material)
    local name = parameter or guess
    if name then
      material:SetTextureParameterValue(name, picture)
      local flat = System.LoadAsset_Blocking('/Engine/EngineMaterials/DefaultNormal.DefaultNormal')
      for _, other in ipairs(all) do   -- the bumps of the other object do not fit
        if flat and other ~= name and other:lower():find('normal') then material:SetTextureParameterValue(other, flat) end
      end
      return
    end
  end
  if bones then return print('the game has no material whose texture could be replaced on ' .. part.name) end
  if lit then print('shown without light, as there is no material here whose texture could be replaced; use another object') end
  local material = component:CreateDynamicMaterialInstance(slot, plainMaterial(), 'None')
  picture = picture or System.LoadAsset_Blocking('/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture')
  if picture then material:SetTextureParameterValue('SlateUI', picture) end
  if not part.picture and not part.image and colour then material:SetVectorParameterValue('TintColorAndOpacity', colour) end
end

-- The engine takes every picture for colours, and makes them darker before it calculates. Pictures of other things must keep
-- their numbers, so this draws them onto a new one that reverses it.
local function numbers(component, bytes)
  local picture = Rendering.ImportBufferAsTexture2D(component, bytes)
  if not picture then return end
  local width, height = picture:Blueprint_GetSizeX(), picture:Blueprint_GetSizeY()
  local target = Rendering.CreateRenderTarget2D(component, width, height, 2, { R = 0, G = 0, B = 0, A = 1 }, false, false)   -- 2: 8 bits for each of 4 colours
  target.TargetGamma = 2.2
  local canvas, size, context = Rendering.BeginDrawCanvasToRenderTarget(component, target)
  canvas:K2_DrawTexture(picture, { X = 0, Y = 0 }, size, { X = 0, Y = 0 }, { X = 1, Y = 1 }, { R = 1, G = 1, B = 1, A = 1 }, 0, 0, { X = 0.5, Y = 0.5 })
  Rendering.EndDrawCanvasToRenderTarget(component, context)
  return target
end

-- The same with the engine's own material for GLB models, which has a place for most of what such a file says.
local function dressOwn(component, slot, part, own, made)
  local look = part.look
  if look and made[look] then return component:SetMaterial(slot, made[look]) end   -- the same as another part
  local material = component:CreateDynamicMaterialInstance(slot, characters.own(look) or own, 'None')
  local picture = loadPicture(component, part, made)
  if picture then material:SetTextureParameterValue('BaseColorTexture', picture) end
  if not look then return end
  made[look] = material
  local colour = look.linear
  material:SetVectorParameterValue('BaseColorFactor', { R = colour[1], G = colour[2], B = colour[3], A = look.alpha })
  material:SetScalarParameterValue('MetallicFactor', look.metal)
  material:SetScalarParameterValue('RoughnessFactor', look.rough)
  material:SetScalarParameterValue('AlphaCutoff', look.cutoff)
  for name, bytes in pairs { NormalTexture = look.bumps, MetallicRoughnessTexture = look.surface, OcclusionTexture = look.shade } do
    local ok, map = true, made['numbers' .. bytes]   -- often one picture for metal, roughness and dark corners
    if not map then
      ok, map = pcall(numbers, component, bytes)
      if ok then made['numbers' .. bytes] = map end
    end
    if ok and map then material:SetTextureParameterValue(name, map)
    else
      print(('cannot use the %s of %s: %s'):format(name, part.name, ok and 'the picture cannot be read' or map))
      if name == 'MetallicRoughnessTexture' then material:SetScalarParameterValue('MetallicFactor', 0) end
    end
  end
  material:SetScalarParameterValue('NormalScale', look.bumpy)
  material:SetScalarParameterValue('OcclusionStrength', look.shady)
  local light, glow = look.light, loadPicture(component, { name = part.name, image = look.glow }, made)
  if glow then material:SetTextureParameterValue('EmissiveTexture', glow) end
  if glow or not look.glow then material:SetVectorParameterValue('EmissiveFactor', { R = light[1], G = light[2], B = light[3], A = 1 }) end
end

function models.take(actor)
  local carrier = carriers[actor]
  carriers[actor] = nil
  pcall(function() actor:K2_DestroyActor() end)   -- it may be gone by now
  if carrier then pcall(function() carrier:K2_DestroyActor() end) end
end

-- The component that physics moves, of a model that is 'loose'. It has the engine's functions for that, such as AddImpulse.
function models.bodyOf(actor)
  return (carriers[actor] or actor).RootComponent
end

-- Starts the animation, and tells what the model is like. `scale`: from the numbers in `data` to those in the level.
local function report(file, data, scale, player, animation)
  if player then
    if not player:play(animation) then print('there is no animation ' .. tostring(animation)) end
    print('animations: ' .. table.concat(player.names, ', '))
  end
  local points, materials, seen, s = 0, 0, {}, data.size
  for _, part in ipairs(data.parts) do
    local look = part.look or part
    points = points + part.count
    if not seen[look] then seen[look], materials = true, materials + 1 end
  end
  print(('%s: %d points, %d materials, %.0f x %.0f x %.0f cm'):format(file:match('[^/]*$'), points, materials, s[1] * scale, s[2] * scale, s[3] * scale))
end

-- Whether a GLB file has bones that move, without reading all of it.
local function hasBones(file)
  if not file:lower():find('%.glb$') then return false end
  local f = io.open(file, 'rb')
  if not f then return false end
  local head = f:read(20)
  local json = head and #head == 20 and f:read((string.unpack('<I4', head, 13))) or ''
  f:close()
  return json:find('"skins"', 1, true) and json:find('"animations"', 1, true) and true or false
end

-- Characters have no shape for collisions, so they get a capsule. If they fall, it is what falls and carries them.
local function embody(actor, data, at, size, turn, near, body, wants)
  if body == 'none' then return end
  local Capsule, capsule = Lens.typeof(Lens.class('Engine.CapsuleComponent')), shapes.capsule(data, 3)
  local m = capsule.middle
  if body == 'still' then
    local place = near:GetTransform()
    place.Translation, place.Rotation, place.Scale3D = { X = m[1], Y = m[2], Z = m[3] }, { X = 0, Y = 0, Z = 0, W = 1 }, { X = 1, Y = 1, Z = 1 }
    local component = actor:AddComponentByClass(Capsule, false, place, false)
    component:SetCapsuleSize(capsule.radius, capsule.half, true)
    cover(component, wants)
    return profile(component, 'BlockAll')
  end
  local sin, cos = math.sin(math.rad(turn)), math.cos(math.rad(turn))
  local carrier, place = spawn(Lens.class('Engine.Actor'), near, { at[1] + (m[1] * cos - m[2] * sin) * size, at[2] + (m[1] * sin + m[2] * cos) * size, at[3] + m[3] * size }, turn)
  carriers[actor] = carrier
  local component = carrier:AddComponentByClass(Capsule, false, place, false)
  component:SetCapsuleSize(capsule.radius * size, capsule.half * size, true)
  component:SetAngularDamping(1000)   -- stays upright
  actor:K2_AttachToActor(carrier, 'None', 1, 1, 1, false)   -- 1: stays where it is
  cover(component, wants)
  letFall(component, wants)
end

local function makeCharacter(file, data, at, size, turn, near, like, parameter, animation, body, wants)
  local actor, component, player = characters.make(file, data, at, size, turn, near)
  if not actor then return print(component .. '; it is shown without moving') end
  local own, fits
  if like then
    local name, tried = characters.shows(component, like, parameter)
    if tried then fits, parameter = name, name or parameter else fits = characters.suits(component, like) end
  end
  if not fits then
    like, parameter = characters.own(), nil   -- the texture was one of the other material
    own = like and characters.suits(component, like)
    if not own then
      like, parameter = characters.shown(component)
      if not like then
        like = characters.material(component)
        if not like then
          like = characters.material(component, true)
          if like then print('no material for characters here surely takes other pictures, so the colours may be wrong; try it in another level') end
        end
      end
      print(like and 'that material does not suit a character; it gets the one of ' .. tostring(like) or 'the game has no material for characters here; try it in another level')
    end
  end
  local made = {}
  if like then for i, part in ipairs(data.parts) do
    if own then dressOwn(component, i - 1, part, like, made) else dress(component, i - 1, part, like, made, parameter, true, true) end
  end end
  embody(actor, data, at, size, turn, near, body, wants)
  report(file, data, size, player, animation)
  return actor, player
end

-- Puts a model into the level. Returns the actor, and what plays its animations; or nil. `near` is any actor there, `like` a material or nil, `turn` in
-- degrees, `parameter` the texture of the material that gets the picture; nil: guess. `animation` is a name or number;
-- nil: the first one; false: the model stands still. `body`: 'still', one can stand on it and nothing moves it (or nil);
-- 'loose', it falls and can be pushed; 'none', everything passes through it.
-- `body` can also be a table: { 'loose', weight = 20, friction = 0.8, bounce = 0.3 }. The weight is in kilograms; friction 0 is like
-- ice, 1 like rubber; bounce goes from 0 to 1, where it nearly comes back up all the way. What is left out is as the engine has
-- it: it works out the weight from the size, 178 for a box of a metre. Only what is loose has a weight.
function models.make(file, at, size, turn, near, like, parameter, animation, body)
  local wants
  body, wants = shapes.body(body)
  if not body then return print(wants) end
  -- Its lowest point must not be in the ground, or it would jump out. `scale`: from the numbers in `data` to those in the level.
  local function above(data, scale)
    return body == 'loose' and { at[1], at[2], at[3] + math.max(0, -data.low[3] * scale) + 2 } or at
  end
  local walks = animation ~= false and characters.supported() and hasBones(file)
  if walks then
    local data, problem = readModel(file, characters.options)
    if not data then return print(problem) end
    if data.nodes and not data.stiff then
      local actor, player = makeCharacter(file, data, above(data, size), size, turn, near, like, parameter, animation, body, wants)
      if actor then return actor, player end
    end
  end
  local scale = size * 100
  local Component = find('ProceduralMeshComponent.ProceduralMeshComponent')
  local options = { convert = function(x, y, z) return { x * scale, z * scale, y * scale } end, uvFromTop = true, real = real, animate = Component and animation ~= false and 'objects' or nil }
  local data, problem = readModel(file, options)
  if not data then return print(problem) end
  local actor, where, player
  if Component then actor, where, player = buildProcedural(Component, data, near, above(data, 1), turn, body, wants)
  elseif find('StaticMeshDescription.StaticMeshDescription') then actor, where = buildStatic(data, near, above(data, 1), turn, body, wants)
  else return print('this game has nothing that can show a new mesh') end
  local made = {}
  for i, part in ipairs(data.parts) do dress(where[i][1], where[i][2], part, like, made, parameter, Component ~= nil) end
  if Component and body == 'still' and where[1] then coverTriangles(where, wants, like) end
  if data.stiff then print('its bones do not move' .. (characters.supported() and '' or ': ' .. select(2, characters.supported()))) end
  report(file, data, 1, player, animation)
  return actor, player
end

-- The material of what is visible of an actor, or only of one of its components.
function models.materialOf(actor, component)
  if tostring(Lens.classof(actor)):find('Landscape') then return end   -- it would be that of the grass on it
  if component and component:GetNumMaterials() > 0 then return component:GetMaterial(0) end
  for _, c in pairs(actor:K2_GetComponentsByClass(Lens.typeof(Lens.class('Engine.MeshComponent')))) do
    if c:IsVisible() and c:GetNumMaterials() > 0 then return c:GetMaterial(0) end
  end
end

function models.actorNamed(name)
  return actorsByName()[name]
end

return models
