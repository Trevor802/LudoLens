-- How Supraland saves and loads, for game-saves.lua.

-- After loading, one stands at the last starting point, not where the game was saved.
-- The hero is replaced with the level, so it is fetched anew each time. These two stay; looking for them takes a moment.
local found = {}
local function statics()
  found.statics = found.statics or Lens.class('Engine.GameplayStatics')
  return found.statics
end
local function instance()
  found.instance = found.instance or Lens.instances(Lens.class('Engine.GameInstance'))[1]
  return found.instance
end
local function hero() return statics().GetPlayerCharacter(instance(), 0) end
local function playing() return statics().GetCurrentLevelName(instance(), true) ~= 'TestMap' and hero() ~= nil end   -- that is the main menu

local game = {
  -- Save1.sav, Save1Slot.sav and the map. The game keeps many old ones by itself, which need no copies.
  files = { 'Save*', '!*_Backup_*' },
}

function game.slots()
  local list, now = {}, playing() and instance():GetCurrentSlot()
  for _, f in ipairs(assert(require('game-saves').files())) do
    local slot = tonumber(f.file:match('^Save(%d+)%.sav$'))
    local save = slot and statics().LoadGameFromSlot('Save' .. slot, 0)
    if save then
      list[#list + 1] = { slot = slot, current = slot == now, details = {
        { 'Coins', save.PlayerCoins }, { 'Health', math.floor(save.PlayerMaxHealth) }, { 'Minutes', math.floor(save.PlayerGameTime / 60) },
        { 'Deaths', save.PlayerDeathCount }, { 'Quest', tostring(save.Quest) } } }
    end
  end
  return list
end

function game.save() hero():SaveSTuff() end

function game.load(slot, wait)
  local old = tostring(hero())
  instance():SetCurrentSlot(slot)
  statics().OpenLevel(instance(), 'Map', true, '')
  wait(function() return tostring(hero()) ~= old and playing() and hero().Health > 0 end, 60)
end

function game.current() return playing() and instance():GetCurrentSlot() or nil end

-- The Blueprints that load are unloaded with each level, and hooks with them. But the first thing that a hero does in a new
-- level is to ask this function of the engine whether there is a Save1. If not, it is a new game.
function game.follow(loaded)
  local known, last = pcall(function() return tostring(hero()) end)
  local coming
  if not known then last = 'nil' end
  Lens.hook(statics(), 'DoesSaveGameExist', { leave = function(call)
    local slot, rest = tostring(call.args[1]):match('^Save(%d+)(.*)$')   -- or Save1_Backup_<time>, if the player picks one of those
    slot = (rest == '' or rest and rest:find('_Backup_', 1, true)) and tonumber(slot)
    if not slot or slot ~= instance():GetCurrentSlot() or statics().GetCurrentLevelName(instance(), true) == 'TestMap' then return end
    if tostring(hero()) == last or coming and getTickCount() - coming < 600000 then return end   -- the menu within a level asks, too
    coming = getTickCount()
    loaded(slot, not call.result, function()
      if not playing() or tostring(hero()) == last or hero().Health <= 0 then return false end
      last, coming = tostring(hero()), nil
      return true
    end)
  end })
end

return game
