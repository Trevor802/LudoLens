-- How Clair Obscur: Expedition 33 saves and loads, for game-saves.lua.

-- The save manager lives as long as the game does, so it is only looked for once. The hero is replaced with the level.
local found = {}
local function class(name)
  found[name] = found[name] or Lens.class(name)
  return found[name]
end
local function manager()
  found.manager = found.manager or Lens.instances(class('Game/Gameplay/Save.BP_SaveManager_C'))[1]
  return found.manager
end
local function hero() return class('Engine.GameplayStatics').GetPlayerCharacter(manager().GameInstanceReference, 0) end
local function playing()
  local level = class('Engine.GameplayStatics').GetCurrentLevelName(manager().GameInstanceReference, true)
  return level ~= 'Level_MainMenu' and hero() ~= nil
end

-- The fields of structs made in Blueprints have a number and an id at the end of their name.
local function filled(struct, values)
  for field in pairs(struct) do
    local value = values[field:match('^(.-)_%d+_%x+$')]
    if value ~= nil then struct[field] = value end
  end
  return struct
end

local game = {
  -- One folder for each Steam account. The list of the saves is in SavesContainer.sav. The rest are settings and the
  -- backups that the game makes by itself.
  files = { '*/EXPEDITION_*.sav', '*/SavesContainer.sav' },
}

function game.slots()
  local saves, list, now = require('game-saves'), {}, playing() and manager().SelectedSlot
  for _, f in ipairs(assert(saves.files())) do
    local slot = tonumber(f.file:match('EXPEDITION_(%d+)%.sav$'))
    local save = slot and class('SandFall.SaveGameHelpers').LoadGameFromPath(saves.place().folder .. '/' .. f.file)
    if save then
      local level = tostring(save.MapToLoad):gsub('^Level_', ''):gsub('_V%d+$', ''):gsub('_', ' ')
      list[#list + 1] = { slot = slot + 1, current = slot == now, details = {
        { 'Level', level }, { 'Chroma', save.Gold }, { 'Minutes', math.floor(save.TimePlayed / 60) }, { 'Finished', save.FinishedGameCount } } }
    end
  end
  return list
end

function game.save() manager():RequestSaveInternal(true, 'LudoLens') end

function game.leave(wait) wait(function() return not manager():IsSaveOrLoadInProgress() end) end

function game.load(slot, wait)
  local m, old = manager(), tostring(hero())
  m:LoadSavesContainer()   -- the list, or the menu would still show the old one
  m:SetSelectedSlot(slot - 1)
  m:RequestLoadGame(filled(m.LoadGameRequest, { SlotName = m:GetSaveNameForSlot(slot - 1), DebugMode = false }), m.LoadGameOverrideParameters)
  wait(function()
    return playing() and tostring(hero()) ~= old and not m:IsSaveOrLoadInProgress() and not m.GameInstanceReference.IsChangingMap
  end, 60)
end

function game.current() return playing() and manager().SelectedSlot + 1 or nil end

function game.follow(loaded)
  local function listen(method, new)
    Lens.hook(class('Game/Gameplay/Save.BP_SaveManager_C'), method, function(call)
      local m, old = call.self, tostring(hero())
      loaded(m.SelectedSlot + 1, new, function()
        return playing() and tostring(hero()) ~= old and not m:IsSaveOrLoadInProgress() and not m.GameInstanceReference.IsChangingMap
      end)
    end)
  end
  listen('ApplySaveDataToGameInstance', false)
  listen('StartNewGame', true)
end

return game
