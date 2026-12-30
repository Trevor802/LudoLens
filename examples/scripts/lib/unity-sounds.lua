-- The part of game-sounds.lua for Unity's own sound system. Files become AudioClips: WAV, MP3 and OGG.

local pick, blocked = require('sound-groups'), require('unity-walls')
local kinds = { wav = 20, mp3 = 13, ogg = 14 }   -- AudioType

local function find(name)
  local ok, class = pcall(Lens.class, name)
  if ok then return class end
end

return function()
  local Source, Clip, Object = find('UnityEngine.AudioSource'), find('UnityEngine.AudioClip'), find('UnityEngine.Object')
  local Listener, GameObject = find('UnityEngine.AudioListener'), find('UnityEngine.GameObject')
  local Requests, Content = find('UnityEngine.Networking.UnityWebRequestMultimedia'), find('UnityEngine.Networking.DownloadHandlerAudioClip')
  local Filter = find('UnityEngine.AudioLowPassFilter')
  if not Source or not Clip or not GameObject then return nil, 'the game has left out the sounds of Unity' end
  if #Lens.instances(Listener) == 0 then return nil, 'nothing listens to the sounds of Unity in this game' end
  local create = pcall(function() return Clip['Create(String,Int32,Int32,Int32,Boolean)'] end)
  if not create and not (Requests and Content) then return nil, 'the game has left out what makes sounds in Unity' end

  local clips, by = {}, {}

  local function add(object, class) return object['AddComponent(Type)'](object, Lens.typeof(class)) end

  -- Without the functions of Unity that read files: WAV only.
  local function decode(file)
    local f = assert(io.open(file, 'rb'))
    local data = f:read('a')
    f:close()
    if data:sub(1, 4) ~= 'RIFF' then error('only WAV files can be read in this game', 0) end
    local at, kind, channels, rate, bits, samples = 13, nil, nil, nil, nil, nil
    while at + 8 <= #data do
      local name, size = string.unpack('<c4I4', data, at)
      if name == 'fmt ' then
        kind, channels, rate, bits = string.unpack('<I2I2I4xxxxxxI2', data, at + 8)
        if kind == 0xFFFE then kind = string.unpack('<I2', data, at + 32) end
      elseif name == 'data' then samples = data:sub(at + 8, at + 7 + size) end
      at = at + 8 + size + size % 2
    end
    if not samples or not channels then error('this WAV file is damaged', 0) end
    if kind ~= 3 or bits ~= 32 then
      if kind ~= 1 or (bits ~= 16 and bits ~= 24) then error('only WAV files with 16, 24 or 32 bits can be read in this game', 0) end
      local form, step, full = bits == 16 and '<i2' or '<i3', bits // 8, 2 ^ (bits - 1)
      local out, some = {}, {}
      for i = 1, #samples - step + 1, step do
        some[#some + 1] = string.pack('<f', string.unpack(form, samples, i) / full)
        if #some == 4096 then out[#out + 1] = table.concat(some) some = {} end
      end
      out[#out + 1] = table.concat(some)
      samples = table.concat(out)
    end
    samples = samples:sub(1, #samples - #samples % (4 * channels))
    local clip = Clip['Create(String,Int32,Int32,Int32,Boolean)'](file:match('[^/\\]*$'), #samples // 4 // channels, channels, rate, false)
    clip['SetData(Single[],Int32)'](clip, samples, 0)
    return clip
  end

  local function keep(entry, clip)
    clip.hideFlags = 32   -- not thrown away with the next level
    entry.clip = clip
  end

  local function load(file)
    local entry = clips[file]
    if entry and not entry.problem then return entry end
    local kind = kinds[(file:match('%.(%w+)$') or ''):lower()]
    if not kind then error('Unity cannot play this kind of file here: only WAV, MP3 and OGG', 0) end
    entry = {}
    local ok = Requests and Content and not by.plain and pcall(function()
      local url = 'file:///' .. file:gsub('\\', '/'):gsub('[^%w/:%._~-]', function(c) return ('%%%02X'):format(c:byte()) end)
      entry.request = Requests['GetAudioClip(String,AudioType)'](url, kind)
      entry.request:SendWebRequest()
    end)
    if not ok then entry.request = nil keep(entry, decode(file)) end
    clips[file] = entry
    return entry
  end

  -- Whether it has been read.
  local function ready(entry, file)
    if entry.clip then return true end
    if entry.problem then error(entry.problem, 0) end
    if not entry.request.isDone then return false end
    local ok, clip = pcall(function() return Content.GetContent(entry.request) end)
    local problem = not ok and clip or entry.request.error
    pcall(function() entry.request:Dispose() end)
    entry.request = nil
    if ok and clip and clip.length > 0 then keep(entry, clip) return true end
    ok, clip = pcall(decode, file)
    if ok then keep(entry, clip) return true end
    entry.problem = 'Unity cannot read ' .. file .. ': ' .. tostring(problem or clip)
    print(entry.problem)
    error(entry.problem, 0)
  end

  local known, asked   -- looking through all sources takes a while, and levels bring others
  local function mixerGroups()
    if known and getTickCount() - asked < 10000 and pcall(function() for _, g in ipairs(known[2]) do g:GetInstanceID() end end) then return known[1], known[2] end
    local names, groups, seen = {}, {}, {}
    local function put(group)
      if not group or seen[group:GetInstanceID()] then return end
      seen[group:GetInstanceID()] = true
      names[#names + 1], groups[#groups + 1] = group.name, group
    end
    for _, source in ipairs(Lens.instances(Source)) do
      pcall(function()
        local group = source.outputAudioMixerGroup
        if not group or seen[group:GetInstanceID()] then return end
        put(group)
        for _, other in pairs(group.audioMixer:FindMatchingGroups('')) do put(other) end   -- all of the same mixer
      end)
    end
    known, asked = { names, groups }, getTickCount()
    return names, groups
  end

  local ear
  local function listener()
    local ok, there = pcall(function() return ear.isActiveAndEnabled end)
    if ok and there then return ear end
    ear = nil
    for _, one in ipairs(Lens.instances(Listener)) do
      if one.isActiveAndEnabled then ear = one end
    end
    return ear
  end

  -- Halves with each doubling of the distance, and ends at `far`.
  local function falloff(source, near, far)
    source.minDistance, source.maxDistance = near, far
    local ok = pcall(function()
      local Curve, Key = Lens.class('UnityEngine.AnimationCurve'), Lens.class('UnityEngine.Keyframe')
      local curve, steps = Curve(), 24
      local function at(d) return math.min(1, near / d) * math.min(1, (far - d) / (far * 0.2)) end
      local first = near / far
      for i = 0, steps do
        local x = first ^ (1 - i / steps)
        curve['AddKey(Single,Single)'](curve, x, math.max(0, at(x * far)))
      end
      source.rolloffMode = 2   -- 2: a curve
      source:SetCustomCurve(0, curve)
    end)
    if not ok then source.rolloffMode = 0 end   -- 0: the usual one, which does not end
  end

  function by.load(file) load(file) end
  function by.groups() return (mixerGroups()) end

  function by.play(file, o)
    local names, groups = mixerGroups()
    local index, problem = pick(names, o.group)
    if o.group and not index then return nil, problem end
    local entry = load(file)
    local body = GameObject('LudoLens sound')
    Object['DontDestroyOnLoad(Object)'](body)
    local source, filter = add(body, Source), nil
    source.playOnAwake, source.dopplerLevel = false, 0
    source.loop, source.pitch, source.volume = o.loop == true, o.pitch, math.min(1, o.volume)
    source.spatialBlend = o.placed and 1 or 0
    if index then source.outputAudioMixerGroup = groups[index] end
    if o.placed then falloff(source, o.near, o.far) end
    if o.walls and Filter then pcall(function() filter = add(body, Filter) filter.cutoffFrequency = 22000 end) end

    local object = o.on and (pcall(function() return o.on.gameObject end) and o.on.gameObject or o.on)
    local one = { started = false, paused = o.paused == true, volume = math.min(1, o.volume), open = 1, looked = 0 }

    local function move()
      if o.at then body.transform.position = o.at
      elseif object then
        local ok, p = pcall(function() return object.transform.position end)
        if ok then body.transform.position = p else object = nil if o.loop then return false end end   -- it ends where it was
      end
      return true
    end

    local function listen(now)   -- a wall in between: quieter, and only the low part comes through
      if not o.walls then return end
      if now - one.looked >= 100 or one.looked == 0 then
        one.looked = now
        if listener() then
          local a, b = ear.transform.position, body.transform.position
          one.wall = blocked({ b.x, b.y, b.z }, { a.x, a.y, a.z }, object)
        end
      end
      local goal = one.wall and 0 or 1
      one.open = one.started and one.open + math.max(-0.25, math.min(0.25, goal - one.open)) or goal
      if filter then filter.cutoffFrequency = 900 * (22000 / 900) ^ one.open end
      source.volume = one.volume * (0.5 + 0.5 * one.open)
    end

    function one.update()
      if not move() then return false end
      if not one.started then
        if not ready(entry, file) then return true end
        source.clip = entry.clip
        listen(getTickCount())
        one.started = true
        if not one.paused then source:Play() end
        return true
      end
      listen(getTickCount())
      return one.paused or source.isPlaying or Listener.pause
    end
    function one.set(c)
      if c.volume then one.volume = math.min(1, c.volume) source.volume = one.volume * (0.5 + 0.5 * one.open) end
      if c.pitch then source.pitch = c.pitch end
      if c.at then o.at = c.at end
      if c.paused ~= nil and c.paused ~= one.paused then
        one.paused = c.paused
        if one.started then
          if c.paused then source:Pause() elseif source.time > 0 then source:UnPause() else source:Play() end
        end
      end
    end
    function one.stop() Object['Destroy(Object)'](body) end
    one.source = source
    if not one.update() then one.stop() return nil, 'the object is gone' end
    return one
  end

  function by.close()
    for _, entry in pairs(clips) do
      if entry.request then pcall(function() entry.request:Dispose() end) end
      if entry.clip then pcall(function() Object['Destroy(Object)'](entry.clip) end) end
    end
    clips = {}
  end
  return by
end
