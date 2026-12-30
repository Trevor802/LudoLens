-- Finds out whether a material of the game really shows a picture one gives it, by trying: many have a texture that only
-- changes details, or none of the names tell which it is.
-- local try = require('unreal-shows')(near)      near: any actor; nil if this game or its settings do not allow to measure
-- try:of(material, names, copy)                  the texture that shows the picture as it is, and how well, 0 to 255; or nil.
--                                                copy(component, slot, material) gives the component a material to change
-- try:close()
--
-- A small square gets a picture with four colours, and a camera of its own looks at it. The camera takes the plain colours,
-- without light. This says whether the picture is at the right place too: some materials repeat it, or lay it over the level.

local System = Lens.class('Engine.KismetSystemLibrary')
local Rendering = Lens.class('Engine.KismetRenderingLibrary')
local spawn = require('unreal-paks').spawn
local png = require('png')

local red, green, blue, yellow = { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 0 }
local dots = 32   -- of the camera's picture, each way
local places = {   -- where to look at the picture, from its top left; at uneven places, so that a repeated one is noticed
  { 0.2, 0.3, red }, { 0.7, 0.2, green }, { 0.3, 0.8, blue }, { 0.8, 0.7, yellow },
}

-- How much of the right colour there is, more than of others.
local function match(seen, want)
  local least, most = 255, 0
  for i, name in ipairs { 'R', 'G', 'B' } do
    if want[i] > 0 then least = math.min(least, seen[name]) else most = math.max(most, seen[name]) end
  end
  return least - most
end

return function(near)
  local actors, try = {}, {}
  function try:close()
    for _, actor in ipairs(actors) do pcall(function() actor:K2_DestroyActor() end) end
    actors = {}
  end

  local component, camera, target, picture
  local function look(want)
    camera:CaptureScene()
    local worst = 255
    for _, p in ipairs(places) do
      -- the camera looks down: up in its picture is x, right is y
      local seen = Rendering.ReadRenderTargetPixel(near, target, math.floor(p[2] * dots), math.floor((1 - p[1]) * dots))
      worst = math.min(worst, match(seen, want or p[3]))
      if worst < 60 then return 0 end
    end
    return worst
  end

  local ok, works = pcall(function()
    local at = near:K2_GetActorLocation()
    local x, y, z = at.X, at.Y, at.Z - 50000
    local square = System.LoadAsset_Blocking('/Engine/BasicShapes/Plane.Plane')
    local paint = System.LoadAsset_Blocking('/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial')
    if not square or not paint then return false end
    actors[1] = spawn(Lens.typeof(Lens.class('Engine.StaticMeshActor')), near, { x, y, z }, 0.37, 0, function(actor)
      actor.StaticMeshComponent:SetMobility(2)
      actor.StaticMeshComponent:SetStaticMesh(square)
    end)
    component = actors[1].StaticMeshComponent
    actors[2] = spawn(Lens.typeof(Lens.class('Engine.SceneCapture2D')), near, { x, y, z + 40 }, 1, 0)
    actors[2]:K2_SetActorLocationAndRotation({ X = x, Y = y, Z = z + 40 }, { Pitch = -90, Yaw = 0, Roll = 0 }, false, true)
    camera = actors[2].CaptureComponent2D
    local black, made = { R = 0, G = 0, B = 0, A = 1 }, nil
    made, target = pcall(Rendering.CreateRenderTarget2D, near, dots, dots, 2, black, false)
    if not made then target = Rendering.CreateRenderTarget2D(near, dots, dots, 2, black, false, false) end   -- since 5.0
    camera.bCaptureEveryFrame, camera.bCaptureOnMovement = false, false
    camera.TextureTarget, camera.FOVAngle = target, 2 * math.deg(math.atan(18.5 / 40))
    camera.CaptureSource = 7          -- the colours before there is light
    camera.PrimitiveRenderMode = 2    -- nothing but this:
    if not pcall(function() camera:ShowOnlyActorComponents(actors[1], false) end) then camera:ShowOnlyActorComponents(actors[1]) end
    picture = Rendering.ImportBufferAsTexture2D(near, png(16, 16, function(px, py)
      return table.unpack(px < 8 and (py < 8 and red or blue) or py < 8 and green or yellow)
    end))
    -- with a material that is known: does the camera see its colour?
    component:CreateDynamicMaterialInstance(0, paint, 'None'):SetVectorParameterValue('Color', { R = 1, G = 0, B = 0, A = 1 })
    return picture and look(red) >= 60
  end)
  if not (ok and works) then try:close() return nil end

  function try:of(material, names, copy)
    local best, most = nil, 0
    for _, name in ipairs(names) do
      copy(component, 0, material):SetTextureParameterValue(name, picture)
      local good = look()
      if good > most then best, most = name, good end
      if most > 200 then break end
    end
    return best, most
  end

  return try
end
