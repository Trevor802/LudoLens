-- Writes to the log which button of the game's menus is clicked, also with a gamepad. Shows how to use Lens.on.
-- Works with buttons of Unity's UI (UnityEngine.UI.Button) and of Unreal's UMG (UMG.Button).
-- Replace the print with whatever a button should do. Other events work the same way, for example
-- Lens.on(slider, 'onValueChanged', function(value) ... end) in Unity and 'OnValueChanged' in Unreal.

local unreal, Button = pcall(Lens.class, 'UMG.Button')
if not unreal then Button = Lens.class('UnityEngine.UI.Button') end
local event = unreal and 'OnClicked' or 'onClick'

local known = {} -- button -> listener

local function add(button)
  if known[button] then return end
  -- Unreal also has the patterns that new menus are copied from. They belong to no player.
  if unreal and not button:GetOwningPlayer() then return end
  local name = tostring(button)
  known[button] = Lens.on(button, event, function() print('clicked: ' .. name) end)
end

local function look()
  for _, button in ipairs(Lens.instances(Button)) do add(button) end
end

-- Menus are often made only when they are opened. Both engines call a method then, so there is no need to look again and again.
if unreal then
  -- Each part of a menu is told when it is shown. Many come at once, so look one time for all of them, right after.
  local waiting = false
  Lens.hook(Lens.class('UMG.UserWidget'), 'Construct', function()
    if waiting then return end
    waiting = true
    createTimer(1, function()
      waiting = false
      look()
    end)
  end)
else
  -- Sliders and the like go through this method as well, but have no onClick.
  Lens.hook(Lens.class('UnityEngine.UI.Selectable'), 'OnEnable', function(call)
    if pcall(function() return call.self.onClick end) then add(call.self) end
  end)
end

look() -- those that are there already
