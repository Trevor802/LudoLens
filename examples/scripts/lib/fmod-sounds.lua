-- The part of game-sounds.lua for Unity games that use FMOD instead of Unity's sounds: WAV, MP3, OGG and FLAC.
-- FMOD.System and the like are structs, on which scripts cannot call methods, so this calls what is behind them.

local pick, blocked = require('sound-groups'), require('unity-walls')
local loopOff, loopNormal, flat, placed, tapered = 0x1, 0x2, 0x8, 0x10, 0x00800000   -- FMOD.MODE
local inBackground = 0x00010000

return function()
  local ok, Manager = pcall(Lens.class, 'FMODUnity.RuntimeManager')
  if not ok then return nil, 'the game has no FMOD' end
  local System, Channel, Sound = Lens.class('FMOD.System'), Lens.class('FMOD.Channel'), Lens.class('FMOD.Sound')
  local system = Manager.CoreSystem.handle
  local files, by = {}, {}

  local function must(result, ...)
    if result ~= 0 then error('FMOD says ' .. tostring(Lens.class('FMOD.Error').String(result)), 0) end
    return ...
  end

  local function load(file, mode)
    local key = mode .. file
    if files[key] then return files[key] end
    local info = Lens.class('System.Activator')['CreateInstance(Type)'](Lens.typeof(Lens.class('FMOD.CREATESOUNDEXINFO')))
    local name, problem = { (file .. '\0'):byte(1, -1) }, nil
    for _, size in ipairs(targetIs64Bit() and { 224, 216, 232 } or { 144, 140, 148 }) do   -- by version of FMOD
      info.cbsize = size
      local got = table.pack(pcall(System['FMOD5_System_CreateSound(IntPtr,Byte[],MODE,CREATESOUNDEXINFO&,IntPtr&)'], system, name, mode | inBackground, info))
      if not got[1] then error(got[2], 0) end
      if got[2] == 0 then files[key] = got[got.n] return files[key] end
      problem = got[2]
    end
    must(problem)
  end

  -- Buses are the volume settings of the game.
  local known, asked   -- it takes a while, and levels bring others
  local function buses()
    if known and getTickCount() - asked < 10000 then return known[1], known[2] end
    local names, list = {}, {}
    pcall(function()
      local Studio, Bank, Bus = Lens.class('FMOD.Studio.System'), Lens.class('FMOD.Studio.Bank'), Lens.class('FMOD.Studio.Bus')
      local function all(count, get, from)
        local _, n = count(from)
        if n == 0 then return {} end
        local zero = {}
        for i = 1, n do zero[i] = 0 end
        local array = Lens.class('System.Array').CreateInstance(Lens.typeof(Lens.class('System.IntPtr')), n)
        get(from, array, n)
        local out = {}
        for _, x in pairs(array) do out[#out + 1] = x end
        return out
      end
      local studio = Manager.StudioSystem.handle
      for _, bank in ipairs(all(Studio.FMOD_Studio_System_GetBankCount, Studio.FMOD_Studio_System_GetBankList, studio)) do
        for _, bus in ipairs(all(Bank.FMOD_Studio_Bank_GetBusCount, Bank.FMOD_Studio_Bank_GetBusList, bank)) do
          local text = Lens.class('System.Runtime.InteropServices.Marshal').AllocHGlobal(512)
          local result = Bus.FMOD_Studio_Bus_GetPath(bus, text, 512)
          if result == 0 then names[#names + 1], list[#list + 1] = readString(text, 512), bus end
          Lens.class('System.Runtime.InteropServices.Marshal').FreeHGlobal(text)
        end
      end
    end)
    known, asked = { names, list }, getTickCount()
    return names, list
  end

  local groups = {}   -- by name: what FMOD plays into
  local usual
  local function group(wanted)
    local held = groups[wanted or usual or '']
    if held then return held[1] end
    local names, list = buses()
    local i, problem = pick(names, wanted)
    if not i then if wanted then error(problem, 0) end return 0 end
    if not wanted then usual = names[i] end
    if not groups[names[i]] then
      local Bus, Studio = Lens.class('FMOD.Studio.Bus'), Lens.class('FMOD.Studio.System')
      Bus.FMOD_Studio_Bus_LockChannelGroup(list[i])
      Studio.FMOD_Studio_System_FlushCommands(Manager.StudioSystem.handle)
      local result, handle = Bus.FMOD_Studio_Bus_GetChannelGroup(list[i])
      if result ~= 0 then Bus.FMOD_Studio_Bus_UnlockChannelGroup(list[i]) return 0 end
      groups[names[i]] = { handle, list[i] }
    end
    return groups[names[i]][1]
  end

  function by.load(file) load(file, loopOff | placed | tapered) end
  function by.groups() return (buses()) end

  function by.play(file, o)
    local sound = load(file, (o.loop and loopNormal or loopOff) | (o.placed and placed | tapered or flat))
    local into = group(o.group)
    local one = { paused = o.paused == true, open = 1, looked = 0 }
    local object, channel = o.on, nil
    local still = { x = 0, y = 0, z = 0 }

    local function where()
      if o.at then return { x = o.at[1], y = o.at[2], z = o.at[3] } end
      if object then
        local ok, p = pcall(function() return object.transform.position end)
        if ok then one.last = { x = p.x, y = p.y, z = p.z } else object = nil end
      end
      return one.last
    end

    local function listen(p)
      if not o.walls then return end
      local now = getTickCount()
      if now - one.looked >= 100 then
        one.looked = now
        local result, ear = System.FMOD5_System_Get3DListenerAttributes(system, 0)
        if result == 0 then one.wall = blocked({ p.x, p.y, p.z }, { ear.x, ear.y, ear.z }, object) end
      end
      one.open = one.open + math.max(-0.25, math.min(0.25, (one.wall and 0 or 1) - one.open))
      Channel.FMOD5_Channel_Set3DOcclusion(channel, 0.7 * (1 - one.open), 0.3 * (1 - one.open))   -- the direct way, and what the room returns
    end

    local function start()   -- once it has been read
      local result, state = Sound.FMOD5_Sound_GetOpenState(sound)
      must(result)
      if state ~= 0 then return end   -- 0: ready
      result, channel = System.FMOD5_System_PlaySound(system, sound, into, true)
      must(result)
      must(Channel.FMOD5_Channel_SetVolume(channel, o.volume))
      must(Channel.FMOD5_Channel_SetPitch(channel, o.pitch))
      if o.placed then
        must(Channel.FMOD5_Channel_Set3DMinMaxDistance(channel, o.near, o.far))
        must(Channel.FMOD5_Channel_Set3DAttributes(channel, where(), still))
        listen(where())
      end
      must(Channel.FMOD5_Channel_SetPaused(channel, one.paused))
    end

    function one.update()
      if not channel then start() return true end
      local result, playing = Channel.FMOD5_Channel_IsPlaying(channel)
      if result ~= 0 or not playing then return false end
      if o.placed then
        local p = where()
        if o.on and not object and o.loop then return false end
        Channel.FMOD5_Channel_Set3DAttributes(channel, p, still)
        listen(p)
      end
      return true
    end
    function one.set(c)
      for name, value in pairs(c) do o[name] = value end
      if c.paused ~= nil then one.paused = c.paused end
      if not channel then return end
      if c.volume then Channel.FMOD5_Channel_SetVolume(channel, c.volume) end
      if c.pitch then Channel.FMOD5_Channel_SetPitch(channel, c.pitch) end
      if c.paused ~= nil then Channel.FMOD5_Channel_SetPaused(channel, c.paused) end
    end
    function one.stop() if channel then Channel.FMOD5_Channel_Stop(channel) end end
    one.update()
    return one
  end

  function by.close()
    for _, sound in pairs(files) do pcall(Sound.FMOD5_Sound_Release, sound) end
    for _, g in pairs(groups) do pcall(Lens.class('FMOD.Studio.Bus').FMOD_Studio_Bus_UnlockChannelGroup, g[2]) end
    files, groups, usual, known = {}, {}, nil, nil
  end
  return by
end
