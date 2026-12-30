-- An empty room with a camera of its own, to look at things without the level around them:
-- local room = require('unreal-room').open()     far above the player, who stays where they are; nil and the reason if it cannot
-- room.at                                        the middle of its floor: { x, y, z } in centimetres. It is 8 metres wide and 4 high
-- room.near                                      an actor in it, for functions that want one, such as models.make
-- room:look(from, to)                            puts the camera at `from` and turns it to `to`, both counted from room.at
-- room:inside()                                  whether the game still shows it
-- room:close()                                   takes everything away and shows the game again. Call it in onDisable
--
-- The level goes on, and so does the player. If another level is loaded, the room is gone; close it and open a new one.

local System = Lens.class('Engine.KismetSystemLibrary')
local Math = Lens.class('Engine.KismetMathLibrary')
local spawn = require('unreal-paks').spawn
local wide, high, thick = 800, 400, 20
local rooms = {}

-- The one that somebody plays. Levels that are loaded but do not run may have others.
function rooms.player()
  for _, controller in ipairs(Lens.instances(Lens.class('Engine.PlayerController'))) do
    local ok, found = pcall(function() return controller.Player and controller.PlayerCameraManager and controller:IsLocalPlayerController() end)
    if ok and found then return controller end
  end
end

-- Hides what the game writes on the screen. Returns a function that shows it again.
local function hideScreen(player)
  local hidden, hud, had = {}, nil, nil
  pcall(function() hud = player.MyHUD had = hud.bShowHUD hud.bShowHUD = false end)
  pcall(function()
    local widgets = Lens.class('UMG.WidgetBlueprintLibrary').GetAllWidgetsOfClass(player, Lens.typeof(Lens.class('UMG.UserWidget')), true)
    for _, widget in pairs(widgets) do
      hidden[#hidden + 1] = { widget, widget:GetVisibility() }
      widget:SetVisibility(1)   -- 1: collapsed
    end
  end)
  return function()
    if had ~= nil then pcall(function() hud.bShowHUD = had end) end
    for _, w in ipairs(hidden) do pcall(function() w[1]:SetVisibility(w[2]) end) end
  end
end

-- The level may be made for sunlight or for the dark, and give the picture other colours. Turns that off while the room is
-- open. Returns a function that turns it on again.
local function plainPicture()
  local off = {}
  for _, class in ipairs { 'Engine.PostProcessVolume', 'Engine.PostProcessComponent' } do
    for _, one in ipairs(Lens.instances(Lens.class(class))) do
      pcall(function() if one.bEnabled then one.bEnabled = false off[#off + 1] = one end end)
    end
  end
  return function()
    for _, one in ipairs(off) do pcall(function() one.bEnabled = true end) end
  end
end

function rooms.open()
  local player = rooms.player()
  if not player then return nil, 'nobody plays here' end
  local cube = System.LoadAsset_Blocking('/Engine/BasicShapes/Cube.Cube')
  if not cube then return nil, 'this game does not have the cube of the engine' end
  local paint = System.LoadAsset_Blocking('/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial')
  local eye = player.PlayerCameraManager:GetCameraLocation()
  local x, y, z = eye.X, eye.Y, eye.Z + 100000   -- a kilometre, as some levels are high
  local actors, room = {}, { at = { x, y, z } }

  local function add(class, at, change)
    local actor = spawn(Lens.typeof(Lens.class(class)), player, { x + at[1], y + at[2], z + at[3] }, 1, 0, change)
    actors[#actors + 1] = actor
    return actor
  end

  local function box(at, size, grey)
    local actor = add('Engine.StaticMeshActor', at, function(actor)
      actor.StaticMeshComponent:SetMobility(2)   -- others cannot get a new mesh
      actor.StaticMeshComponent:SetStaticMesh(cube)
    end)
    actor:SetActorScale3D({ X = size[1] / 100, Y = size[2] / 100, Z = size[3] / 100 })
    if paint then actor.StaticMeshComponent:CreateDynamicMaterialInstance(0, paint, 'None'):SetVectorParameterValue('Color', { grey, grey, grey, 1 }) end
    return actor
  end

  local function light(at, strength, shadows)
    local part = add('Engine.PointLight', at, function(actor) actor.PointLightComponent:SetMobility(2) end).PointLightComponent
    part:SetIntensity(strength)
    part:SetAttenuationRadius(2000)
    part:SetCastShadows(shadows)
  end

  local camera, showScreen, showColours, timer

  function room:look(from, to)
    local a, b = { X = x + from[1], Y = y + from[2], Z = z + from[3] }, { X = x + to[1], Y = y + to[2], Z = z + to[3] }
    camera:K2_SetActorLocationAndRotation(a, Math.FindLookAtRotation(a, b), false, true)
  end

  function room:inside()
    local ok, seen = pcall(function() return player:GetViewTarget() == camera end)
    return ok and seen
  end

  function room:close()
    if timer then timer.destroy() timer = nil end
    pcall(function() player:SetViewTargetWithBlend(room.before or player:K2_GetPawn(), 0, 0, 0, false) end)
    if showScreen then showScreen() showScreen = nil end
    if showColours then showColours() showColours = nil end
    while #actors > 0 do local actor = table.remove(actors) pcall(function() actor:K2_DestroyActor() end) end
  end

  local ok, problem = pcall(function()
    local w, h, t = wide, high, thick
    room.near = box({ 0, 0, -t / 2 }, { w, w, t }, 0.25)
    box({ 0, 0, h + t / 2 }, { w, w, t }, 0.5)
    for _, s in ipairs { -1, 1 } do
      box({ s * (w + t) / 2, 0, h / 2 }, { t, w + 2 * t, h + 2 * t }, 0.5)
      box({ 0, s * (w + t) / 2, h / 2 }, { w + 2 * t, t, h + 2 * t }, 0.5)
    end
    light({ -250, -200, 350 }, 10000, true)
    light({ -250, 250, 250 }, 4000, false)
    camera = add('Engine.CameraActor', { -380, 0, 150 })
    camera.CameraComponent:SetConstraintAspectRatio(false)
    camera.CameraComponent:SetFieldOfView(50)
    room:look({ -380, 0, 150 }, { 0, 0, 90 })
    room.before = player:GetViewTarget()
    showScreen, showColours = hideScreen(player), plainPicture()
    player:SetViewTargetWithBlend(camera, 0, 0, 0, false)
  end)
  if not ok then room:close() return nil, problem end

  timer = createTimer()   -- some games take the view back
  timer.Interval = 100
  timer.OnTimer = function()
    if not pcall(function() if player:GetViewTarget() ~= camera then player:SetViewTargetWithBlend(camera, 0, 0, 0, false) end end) then timer.destroy() timer = nil end
  end
  return room
end

return rooms
