-- Tells every second where the camera is. Shows timers and how to call methods.

local unreal = pcall(Lens.class, 'Engine.Actor') -- the engines have different classes

local function position()
  if unreal then
    for _, camera in ipairs(Lens.instances(Lens.class('Engine.PlayerCameraManager'))) do
      local p = camera:GetCameraLocation() -- object:Method(arguments)
      return p.X, p.Y, p.Z
    end
  else
    local camera = Lens.class('UnityEngine.Camera').main -- nil if the scene has no main camera
    if camera then
      local p = camera.transform.position
      return p.x, p.y, p.z
    end
  end
end

function onEnable()
  local timer = createTimer() -- ends together with the script
  timer.Interval = 1000 -- milliseconds
  timer.OnTimer = function()
    local x, y, z = position()
    if x then print(string.format('camera at %.1f, %.1f, %.1f', x, y, z)) end
  end
end
