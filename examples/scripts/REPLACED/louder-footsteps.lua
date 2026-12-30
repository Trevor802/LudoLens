-- Changes the volume of the footsteps. F9 switches between the new and the original one.

-- Change the number and save: it applies at once.
-- Untick the script to get the original volume back. F9 switches between the two.
local gain = 2  -- 1 = original, 2 = about +6 dB, 4 = about +12 dB; at most 10

local path = 'bus:/PC/PC Foley/PC Step'
local Runtime = Lens.class('FMODUnity.RuntimeManager')
local Bus = Lens.class('FMOD.Studio.Bus')
local louder = true
local handle, original  -- of the footsteps, and the volume the game gave them

local function find()
  local found, bus = pcall(function() return Runtime.GetBus(path) end)
  if not found or bus.handle == 0 then  -- its sounds are not loaded yet
    handle = nil
  elseif bus.handle ~= handle then
    local result, volume = Bus.FMOD_Studio_Bus_GetVolume(bus.handle)  -- the volume is an out parameter
    if result == 0 then handle, original = bus.handle, volume end
    return result == 0
  end
end

local function apply()
  if not handle then return end
  local volume = louder and original * gain or original
  local result = Bus.FMOD_Studio_Bus_SetVolume(handle, volume)
  print(result == 0 and 'footsteps: volume ' .. original .. ' -> ' .. volume or 'footsteps: FMOD error ' .. result)
end

function onEnable()
  gain = math.max(0, math.min(gain, 10))
  if find() then apply() end
  local timer = createTimer()  -- the sounds may load later, or anew
  timer.Interval = 1000
  timer.OnTimer = function() if find() then apply() end end
  createHotkeyEx(function()
    louder = not louder
    apply()
  end, nil, VK_F9)
end

function onDisable()
  louder = false
  apply()
end
