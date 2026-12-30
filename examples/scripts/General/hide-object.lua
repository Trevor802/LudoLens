-- F9 hides the object under the mouse, F10 brings the last one back.

local hideKey, backKey = 'F9', 'F10'
local unreal = pcall(Lens.class, 'Engine.Actor') -- the engines have different classes
local hidden = {}

local function show(object, visible)
  if unreal then object:SetActorHiddenInGame(not visible) else object:SetActive(visible) end
end

function onEnable()
  Lens.onKey(hideKey, function(hit)
    if not hit then return end
    show(hit.object, false)
    hidden[#hidden + 1] = hit.object
    print('hidden:', hit.object)
  end)
  Lens.onKey(backKey, function()
    local object = table.remove(hidden)
    if object then pcall(show, object, true) end
  end)
end

function onDisable()
  -- An object may be gone by now, which would be an error without pcall.
  for _, object in ipairs(hidden) do pcall(show, object, true) end
end
