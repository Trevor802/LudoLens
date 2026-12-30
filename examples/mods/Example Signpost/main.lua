-- U, or another key that is chosen in the panel, puts a signpost where the mouse points. They disappear when the mod is turned off.
--
-- A mod is a folder with everything it needs: mod.json says what it is, this file is what runs, `lib` has modules for
-- require(), and `assets` the files that Lens.assets leads to. Copy the folder to begin a mod of your own.

local place = require('place')   -- lib/place.lua of this mod
local signs = {}
local config = Lens.config { key = VK_U }   -- kept when the user changes it
local hotkey

function onEnable()
  hotkey = createHotkeyEx(function()
    local hit = Lens.pick()
    if not hit then return print('nothing solid there') end
    signs[#signs + 1] = place.put(Lens.assets .. '/signpost.obj', hit)
  end, nil, config.key)
end

local function clear()
  while #signs > 0 do place.take(table.remove(signs)) end
end
function onDisable() clear() end

-- The controls of this mod in the panel. This runs beside the game, so what changes the game goes through queue().
function onDraw()
  local changed
  config.key, changed = ImGui.KeyButton('Put a signpost', config.key)
  if changed then hotkey.setKeys(config.key) end
  if ImGui.Button('Take all away') then queue(clear) end
end
