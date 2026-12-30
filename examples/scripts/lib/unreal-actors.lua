-- require('unreal-actors')() returns all actors by name. Those that the game is just removing are left out: right after a new
-- level has been loaded, there may still be some of the old one, and any call with them would be an error.

local System = Lens.class('Engine.KismetSystemLibrary')

return function()
  local byName = {}
  for _, actor in ipairs(Lens.instances(Lens.class('Engine.Actor'))) do
    local ok, name = pcall(System.GetObjectName, actor)
    if ok and not byName[name] then byName[name] = actor end
  end
  return byName
end
