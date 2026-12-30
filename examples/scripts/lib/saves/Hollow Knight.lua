-- How Hollow Knight saves and loads, for game-saves.lua.

-- It remembers progress, not places: after loading, the knight sits on the last bench, wherever the game was saved.
local MENU, PLAYING, PAUSED = 1, 4, 5   -- GlobalEnums.GameState

-- Going to the menu replaces it, so it is fetched anew each time.
local function manager() return Lens.class('GameManager').instance end

local game = {
  -- user1.dat, its copies .bak1 and those of each version. shared.dat and AppConfig.ini are settings.
  files = { 'user?.dat', 'user?.dat.bak*', 'user?_*.dat' },
}

function game.slots(wait)
  local here, list, got = manager(), {}, nil
  local now = here.gameState ~= MENU and here.profileID or 0
  -- The game hands its infos to a function of its own, which Lua cannot be. So this listens to where they are made.
  local hook = Lens.hook(Lens.class('SaveStats'), '.ctor', function(call)
    local a = call.args
    got = { { 'Geo', a[2] }, { 'Health', a[1] }, { 'Hours', math.floor(a[4] / 360) / 10 }, { 'Completion', math.floor(a[8]) .. '%' } }
  end)
  local ok, problem = pcall(function()
    for _, f in ipairs(assert(require('game-saves').files())) do
      local slot = tonumber(f.file:match('^user(%d)%.dat$'))
      if slot then
        got = nil
        here:GetSaveStatsForSlot(slot, nil)
        wait(function() return got end, 5)
        list[#list + 1] = { slot = slot, current = slot == now, details = got }
      end
    end
  end)
  hook.remove()
  if not ok then error(problem, 0) end
  return list
end

function game.save()
  local here = manager()
  if here.gameState == MENU then error('no save is being played', 0) end   -- it would write a user.dat of no slot
  here['SaveGame()'](here)
end

function game.leave(wait)
  local here = manager()
  if here.gameState == MENU then return end
  here:StartCoroutine(here:ReturnToMainMenu('DontSave', nil))
  wait(function() local m = manager() return m.gameState == MENU and m.sceneName == 'Menu_Title' end)
end

function game.load(slot, wait)
  manager():LoadGameFromUI(slot)
  wait(function() return manager().gameState == PLAYING end)
end

function game.current()
  local here = manager()
  return here.gameState ~= MENU and here.profileID or nil
end

function game.follow(loaded)
  local class = Lens.class('GameManager')
  local function ready() return manager().gameState == PLAYING end
  Lens.hook(class, 'SetLoadedGameData(SaveGameData,System.Int32)', function(call) loaded(call.args[2], false, ready) end)
  Lens.hook(class, 'StartNewGame', function(call) loaded(call.self.profileID, true, ready) end)
end

return game
