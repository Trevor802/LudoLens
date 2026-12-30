-- The part of game-sounds.lua for Unreal: the media player of the engine reads the file, and a component in the level plays
-- it like any other sound. WAV, MP3 and M4A. Opening takes a moment, so players that are done are kept for the next time.

local pick = require('sound-groups')
local room = require('unreal-room')

local function find(name)
  local ok, class = pcall(Lens.class, name)
  if ok then return class end
end

return function()
  local Player, Component = find('MediaAssets.MediaPlayer'), find('MediaAssets.MediaSoundComponent')
  local Attenuation = find('Engine.SoundAttenuation')
  if not Player or not Component or not Attenuation then return nil, 'the game has left out the media player of Unreal' end
  local Statics, Actor, System = Lens.class('Engine.GameplayStatics'), Lens.class('Engine.Actor'), Lens.class('Engine.KismetSystemLibrary')
  local spawn = require('unreal-paks').spawn
  local idle, by = {}, {}   -- players that have a file open, by its path

  local one
  local function near()
    if not (one and pcall(function() return one.PlayerCameraManager:GetCameraLocation() end)) then one = room.player() end
    return one or error('there is no player yet', 0)
  end

  local function open(file)
    for i, kept in ipairs(idle[file] or {}) do
      if getTickCount() >= kept.from then
        table.remove(idle[file], i)
        if pcall(function() return kept.player:GetUrl() end) then return kept.player end
        break
      end
    end
    local player = Statics.SpawnObject(Lens.typeof(Player), Statics.GetGameInstance(near()))   -- lives longer than a level
    player.PlayOnOpen = false
    if not player:OpenFile((file:gsub('\\', '/'))) then error('Unreal cannot open ' .. file, 0) end
    return player
  end

  local function release(file, player, used)
    pcall(function()
      idle[file] = idle[file] or {}
      if #idle[file] >= 8 then return player:Close() end
      if used then player:Pause() player:Rewind() end
      table.insert(idle[file], { player = player, from = getTickCount() + (used and 300 or 0) })   -- silent if it plays again at once
    end)
  end

  local known, asked   -- looking through all objects takes a while, and levels bring others
  local function classes()
    if known and getTickCount() - asked < 10000 and pcall(function() for _, c in ipairs(known[2]) do System.GetObjectName(c) end end) then return known[1], known[2] end
    local names, list = {}, {}
    for _, class in ipairs(Lens.instances(Lens.class('Engine.SoundClass'))) do
      names[#names + 1], list[#list + 1] = System.GetObjectName(class), class
    end
    known, asked = { names, list }, getTickCount()
    return names, list
  end

  function by.load(file)
    if not (idle[file] and idle[file][1]) then release(file, open(file)) end
  end
  function by.groups() return (classes()) end

  function by.play(file, o)
    local names, list = classes()
    local index, problem = pick(names, o.group)
    if o.group and not index then return nil, problem end
    local player = near()
    local ear = player.PlayerCameraManager:GetCameraLocation()
    local function lift(p)   -- off what it lies on, which would be a wall otherwise
      local d = { ear.X - p[1], ear.Y - p[2], ear.Z - p[3] }
      local part = math.min(1, 10 / math.max(1, (d[1] ^ 2 + d[2] ^ 2 + d[3] ^ 2) ^ 0.5))
      return { X = p[1] + d[1] * part, Y = p[2] + d[2] * part, Z = p[3] + d[3] * part }
    end
    -- A sound on an object belongs to it: it moves with it, and the engine knows that it is no wall.
    local at = o.at and lift(o.at) or ear
    local body = o.on or spawn(Lens.typeof(Actor), player, { at.X, at.Y, at.Z }, 1, 0)
    local transform = player:GetTransform()
    transform.Translation, transform.Rotation, transform.Scale3D = o.on and { X = 0, Y = 0, Z = 0 } or at, { X = 0, Y = 0, Z = 0, W = 1 }, { X = 1, Y = 1, Z = 1 }
    local component = body:AddComponentByClass(Lens.typeof(Component), false, transform, true)   -- true: not finished, as it looks at these only once
    if index then component.SoundClass = list[index] end
    component.bAllowSpatialization = o.placed
    if o.placed then
      local how = Statics.SpawnObject(Lens.typeof(Attenuation), component)
      how.Attenuation = {
        bAttenuate = true, bSpatialize = true, DistanceAlgorithm = 2,   -- 2: halves with each doubling of the distance
        AttenuationShapeExtents = { X = o.near, Y = 0, Z = 0 }, FalloffDistance = o.far - o.near,
        bEnableReverbSend = true,
        bEnableOcclusion = o.walls, OcclusionLowPassFilterFrequency = 900, OcclusionVolumeAttenuation = 0.5, OcclusionInterpolationTime = 0.15,
      }
      component.AttenuationSettings = how
    end
    body:FinishAddComponent(component, false, transform)
    if not o.on then component:K2_SetWorldLocation(at, false, true) end
    local media = open(file)
    media:SetLooping(o.loop == true)
    component:SetMediaPlayer(media)
    component:SetVolumeMultiplier(o.volume)
    component:Start()

    local one = { started = false, paused = o.paused == true, since = getTickCount() }
    local function pitch(x) if x ~= 1 or one.pitched then one.pitched = true component.AudioComponent:SetPitchMultiplier(x) end end

    function one.update()
      if not pcall(function() return component:K2_GetComponentLocation() end) then return false end   -- gone with its object, or with the level
      if not one.started then
        if media:HasError() then print('Unreal cannot play ' .. file) return false end
        if not media:IsReady() then return getTickCount() - one.since < 10000 end
        pcall(pitch, o.pitch)
        one.started = true
        if not one.paused then media:Play() one.used, one.since = true, getTickCount() end
        return true
      end
      return one.paused or media:IsPlaying() or getTickCount() - one.since < 300   -- it takes a moment to begin
    end
    function one.set(c)
      if c.volume then component:SetVolumeMultiplier(c.volume) end
      if c.pitch then o.pitch = c.pitch if one.started then pitch(c.pitch) end end
      if c.at then component:K2_SetWorldLocation(lift(c.at), false, true) end
      if c.paused ~= nil then
        one.paused = c.paused
        if one.started then if c.paused then media:Pause() else media:Play() one.used, one.since = true, getTickCount() end end
      end
    end
    function one.stop()
      pcall(function() component:Stop() end)
      release(file, media, one.used)
      pcall(function() if o.on then component:K2_DestroyComponent(component) else body:K2_DestroyActor() end end)
    end
    one.component, one.media = component, media
    one.update()
    return one
  end

  function by.close()
    for _, list in pairs(idle) do for _, kept in ipairs(list) do pcall(function() kept.player:Close() end) end end
    idle = {}
  end
  return by
end
