-- The part of particles.lua for Unreal: a mesh that is made anew in each frame, with a part for each colour.
-- The material is the one that the engine has for screens in the level, which most games come with.

local Math = Lens.class('Engine.KismetMathLibrary')
local double = Math.MakeVector(1 / 3, 0, 0).X == 1 / 3   -- version 5 of the engine
local by = { corners = double and '<dddddddddddd' or '<ffffffffffff' }
local Statics, Rendering, Actor = Lens.class('Engine.GameplayStatics'), Lens.class('Engine.KismetRenderingLibrary'), Lens.class('Engine.Actor')
local room, paks = require('unreal-room'), require('unreal-paks')
local screen = '/Engine/EngineMaterials/Widget3DPassThrough_Translucent'

local one
local function player()
  if not (one and pcall(function() return one.PlayerCameraManager:GetCameraRotation() end)) then one = room.player() end
  return one or error('there is no player yet', 0)
end

function by.clock() return Statics.GetTimeSeconds(player()) end
function by.placeOf(object)
  local p = object:K2_GetActorLocation()
  return { p.X, p.Y, p.Z }
end
function by.facing()
  local turn = player().PlayerCameraManager:GetCameraRotation()
  local r, u = Math.GetRightVector(turn), Math.GetUpVector(turn)
  return { r.X, r.Y, r.Z }, { u.X, u.Y, u.Z }
end

function by.make(bytes, at, shades, o)
  local ok, Component = pcall(Lens.class, 'ProceduralMeshComponent.ProceduralMeshComponent')
  if not ok then return nil, 'the game has left out the part of the engine that shows meshes made by scripts' end
  local base = paks.load(screen)
  if not base then return nil, 'the game has no material that this could use' end
  local texture = Rendering.ImportBufferAsTexture2D(player(), bytes)
  if not texture then return nil, 'cannot read the picture' end
  local actor = paks.spawn(Lens.typeof(Actor), player(), at, 1, 0)
  local show = {}
  function show.remove() actor:K2_DestroyActor() end
  local made, problem = pcall(function()
    local transform = player():GetTransform()
    transform.Translation, transform.Rotation, transform.Scale3D = { X = at[1], Y = at[2], Z = at[3] }, { X = 0, Y = 0, Z = 0, W = 1 }, { X = 1, Y = 1, Z = 1 }
    local component = actor:AddComponentByClass(Lens.typeof(Component), false, transform, false)
    component:K2_SetWorldLocation(transform.Translation, false, true)
    component:SetCollisionEnabled(0)
    component:SetCastShadow(false)
    local bright = o.glow and 4 or 1   -- more than white shines in the picture of the game
    for i, c in ipairs(shades) do
      local material = component:CreateDynamicMaterialInstance(i - 1, base, 'None')
      material:SetTextureParameterValue('SlateUI', texture)
      material:SetVectorParameterValue('TintColorAndOpacity', { R = c[1] * bright, G = c[2] * bright, B = c[3] * bright, A = c[4] })
    end
    local uv, faces = string.pack(double and '<dddddddd' or '<ffffffff', 0, 1, 1, 1, 1, 0, 0, 0), {}
    local function face(count)   -- the other way round, they would be black
      for i = #faces, count - 1 do faces[i + 1] = string.pack('<i4i4i4i4i4i4', i * 4, i * 4 + 1, i * 4 + 2, i * 4, i * 4 + 2, i * 4 + 3) end
      return table.concat(faces, '', 1, count)
    end
    local had = {}
    function show.draw(corners)
      for i, group in ipairs(corners) do
        local count = #group
        if count > 0 then component:CreateMeshSection(i - 1, table.concat(group), face(count), {}, uv:rep(count), {}, {}, false)
        elseif had[i] then component:ClearMeshSection(i - 1) end
        had[i] = count > 0
      end
    end
  end)
  if not made then pcall(show.remove) return nil, problem end
  return show
end

return by
