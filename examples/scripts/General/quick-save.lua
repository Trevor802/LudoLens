-- F6 saves the game and keeps a backup, F7 goes back to the newest one; other keys can be chosen below. For games with a script in lib/saves.

-- The backups are in the folder saves of LudoLens. F7 also backs up what it replaces, so nothing is lost.
-- Loading brings back what the game itself saves: often the last checkpoint and not the exact place.
local saves = require('game-saves')
local config = Lens.config { save = VK_F6, back = VK_F7 }
local save_key, back_key

local function text(b)
  local parts = { os.date('%H:%M:%S', b.made) }
  for _, s in ipairs(b.info and b.info.slots or {}) do
    if s.current then for _, d in ipairs(s.details or {}) do parts[#parts + 1] = d[1] .. ' ' .. tostring(d[2]) end end
  end
  return table.concat(parts, ', ')
end

local function save()
  saves.save(function(made, problem)
    print(made and 'saved: ' .. text(made) or 'not saved: ' .. problem)
  end, 'Quick save')
end

local function back()
  for _, b in ipairs(saves.backups()) do
    if not b.automatic then
      return saves.restore(b.id, function(done, problem)
        print(done and 'back at: ' .. text(done) or 'not loaded: ' .. problem)
      end)
    end
  end
  print('there is no backup yet')
end

function onEnable()
  save_key = createHotkeyEx(save, nil, config.save)
  back_key = createHotkeyEx(back, nil, config.back)
  local where, problem = saves.place()
  print(where and 'the saves are in ' .. where.folder or problem)
end

function onDraw()
  local changed
  config.save, changed = ImGui.KeyButton('Save', config.save)
  if changed then save_key.setKeys(config.save) end
  config.back, changed = ImGui.KeyButton('Go back', config.back)
  if changed then back_key.setKeys(config.back) end
  if ImGui.Button('Save now') then queue(save) end
  ImGui.SameLine()
  if ImGui.Button('Go back now') then queue(back) end
end
