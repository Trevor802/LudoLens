-- Lists the saves of the game, backs them up, puts them back and lets the game load them, all while it runs:
-- local saves = require('game-saves')
-- saves.save(done, name)        the game saves now, and the result is backed up, as is what it replaces
-- saves.backup(done, name)      only copies what is there
-- saves.restore(id, done)       puts a backup back and lets the game load it; it backs up what was there before
-- saves.reload(done)            the game loads its last save again
-- saves.slots(done)             done(list): what the game says about its saves
-- saves.backups()               the backups, the newest first: id, name, automatic, made, saved, size, count, info
-- saves.files()                 the files that count as saves: file, size, time
-- saves.abilities()             { save = true, load = true }: what is known about this game
-- saves.place()                 where the saves are: folder, files, source
--
-- All of these take a moment, so they call `done` at the end, if there is one: done(result), or done(nil, reason) if it
-- failed. Only one runs at a time.
--
-- How a game saves and loads is different in each. A module lib/saves/<name of the game>.lua knows it, see 'Hollow Knight',
-- 'Supraland' and 'Expedition 33' there. It returns a table; everything in it may be missing:
--   folder, files        where the saves are and which files, such as { 'user*.dat', '!*_old.dat' }
--   slots(wait)          a list of { slot = 1, current = true, details = { { 'Geo', 300 }, ... } }
--   save(wait)           asks the game to save. Whether it has written its files is noticed here, so no checks are needed
--   leave(wait)          goes to where the game leaves its files alone, such as the main menu; if that is needed
--   load(slot, wait)     loads a save and returns when one can play
--   current()            the slot that is being played, or nil; for Lens.data, as is
--   follow(loaded)       listens to the game loading saves, also from its own menu: loaded(slot, new, ready) right when it
--                        does, before it saves again. `new` for a new game, ready() is true once one can play
-- wait(condition, seconds) comes back when condition() is true, with what it gave. It is an error if that takes longer; 30
-- seconds if left out. wait(0.5) just waits. The game goes on meanwhile, so get objects anew after it.
--
-- Without such a module, the files are found if they are where most games have them, and one has to load them in the
-- menu of the game. Before anything is put back at a place that was only guessed, the user has to agree to it:
-- Lens.saves.use(saves.place())

local saves = {}
local game, looked, problem
local busy = false

local function script()
  if looked then return game end
  looked, game = true, {}
  local name = Lens.saves.script()
  if name then
    local ok, made = pcall(require, name)
    if ok and type(made) == 'table' then game = made else problem = tostring(made) end
  end
  return game
end

-- ---- doing things one after the other ----

local function resume(thread, ...)
  local ok, condition, seconds = coroutine.resume(thread, ...)
  if not ok then error(condition, 0) end
  if coroutine.status(thread) == 'dead' then return end
  local start, timer = getTickCount(), createTimer()
  timer.Interval = 50
  timer.OnTimer = function()
    local passed, good, value = (getTickCount() - start) / 1000, true, nil
    if type(condition) == 'number' then value = passed >= condition else good, value = pcall(condition) end
    -- Objects can be gone for a moment while a level loads, so an error only counts at the end.
    if good and value then
      timer.destroy()
      resume(thread, value)
    elseif type(condition) == 'function' and passed > (seconds or 30) then
      timer.destroy()
      resume(thread, nil, good and 'the game did not get there in time' or tostring(value))
    end
  end
end

local function wait(condition, seconds)
  local value, late = coroutine.yield(condition, seconds)
  if late then error(late, 2) end
  return value
end

local function run(done, work)
  if busy then
    if done then done(nil, 'something else is still being done with the saves') end
    return
  end
  busy = true
  resume(coroutine.create(function()
    local result = table.pack(pcall(function()
      -- Another script, or the panel, may be at it. That rarely takes long.
      local function mine() return Lens.saves.lock(true) end
      if not mine() and not pcall(wait, mine, 10) then error('something else is still being done with the saves', 0) end
      return work()
    end))
    Lens.saves.lock(false)
    busy = false
    if not result[1] then result = { false, nil, tostring(result[2]), n = 3 } end
    if done then done(table.unpack(result, 2, result.n)) elseif result[3] then print('saves: ' .. tostring(result[3])) end
  end))
end

-- ---- where they are ----

local folder   -- the one that games of this engine usually have
local function usual()
  if folder then return folder end
  local ok, path = pcall(function() return Lens.class('UnityEngine.Application').persistentDataPath end)
  if not ok or not path then
    ok, path = pcall(function() return Lens.class('Engine.KismetSystemLibrary').GetProjectSavedDirectory() end)
    path = ok and path and path .. 'SaveGames'
  end
  folder = path or nil
  return folder or ''
end

local guess, guessed_at   -- looking for it takes a moment

function saves.place()
  local mine = Lens.saves.place()
  if mine then return mine end
  local own = script()
  if own.folder or own.files then
    return { folder = own.folder or usual(), files = own.files or {}, source = 'script' }
  end
  if guess then return guess end
  local why
  if not guessed_at or getTickCount() - guessed_at > 10000 then
    local found
    found, why = Lens.saves.find(usual())
    guess, guessed_at = found and found[1], getTickCount()
    if guess then return guess end
  end
  return nil, problem or why or 'the saves of this game were not found; say where they are: Lens.saves.use { folder = "C:/..." }'
end

local function place()
  local where, why = saves.place()
  if not where then error(why, 0) end
  return where
end

function saves.files()
  local where, why = saves.place()
  if not where then return nil, why end
  return Lens.saves.files(where)
end

local function stamp(where)
  local parts = {}
  for i, f in ipairs(assert(Lens.saves.files(where))) do parts[i] = f.file .. ' ' .. f.size .. ' ' .. f.stamp end
  return table.concat(parts, '\n')
end

-- Until the game has not written anything for a moment.
local function quiet(where)
  local last, since = stamp(where), getTickCount()
  wait(function()
    local now = stamp(where)
    if now ~= last then last, since = now, getTickCount() end
    return getTickCount() - since >= 400
  end)
end

-- ---- what one can do ----

local function details()
  local own = script()
  if not own.slots then return {} end
  local ok, list = pcall(own.slots, wait)
  if not ok then
    print('saves: the infos could not be read: ' .. tostring(list))
    return {}
  end
  return list
end

local function current(list)
  for _, s in ipairs(list) do if s.current then return s end end
end

local function copy(where, name, automatic)
  quiet(where)
  local list = details()
  local now = current(list)
  local info = { slots = #list > 0 and list or nil, slot = now and now.slot or nil }
  for _ = 1, 20 do
    local made, why = Lens.saves.backup(where, { name = name or '', automatic = automatic, info = info })
    if made then return made end
    if made == nil then error(why, 0) end
    wait(0.2)   -- the game was writing
  end
  error('the game does not stop writing its saves', 0)
end

local function keep(where)
  quiet(where)
  local files, size, newest = assert(Lens.saves.files(where)), 0, 0
  if #files == 0 then return end
  for _, f in ipairs(files) do size, newest = size + f.size, math.max(newest, f.time) end
  for _, b in ipairs(Lens.saves.list()) do
    if b.saved == newest and b.size == size and b.count == #files then return end   -- there is one already
  end
  copy(where, '', true)
end

function saves.abilities()
  local own = script()
  return { save = own.save ~= nil, load = own.load ~= nil }
end

function saves.slots(done) run(done, details) end

-- For Lens.data. heard(slot, new) gives a function that is called when one can play. False if this game does not tell.
function saves.follow(heard)
  local own = script()
  if not own.follow or not own.current then return false end
  own.follow(function(slot, new, ready)
    local begin = heard(slot, new)
    resume(coroutine.create(function()
      if pcall(wait, ready, 600) then begin() end   -- a new game can begin with a long film
    end))
  end)
  return true
end

function saves.current()
  local ok, slot = pcall(script().current)   -- at the very start of a game there is nothing to ask yet
  return ok and slot or nil
end

function saves.backups() return Lens.saves.list() end

function saves.backup(done, name)
  run(done, function() return copy(place(), name) end)
end

function saves.save(done, name)
  run(done, function()
    local own = script()
    if not own.save then error(problem or 'there is no script for the saves of this game', 0) end
    local where = place()
    -- Whether this is a good moment is not known here, so one can always go back to what was there.
    keep(where)
    local before = stamp(where)
    own.save(wait)
    if not pcall(wait, function() return stamp(where) ~= before end, 10) then error('the game has not saved', 0) end
    return copy(where, name)
  end)
end

local function load(slot)
  local own = script()
  if not own.load or not slot then return 'now load it in the menu of the game' end
  own.load(slot, wait)
end

function saves.restore(id, done)
  run(done, function()
    local where, wanted = place(), nil
    if where.source == 'steam' or where.source == 'engine' then
      error('first agree to where the saves are: Lens.saves.use(require("game-saves").place())   -- ' .. where.folder, 0)
    end
    for _, b in ipairs(Lens.saves.list()) do if b.id == id then wanted = b end end
    if not wanted then error('there is no backup ' .. tostring(id), 0) end
    local now = current(details())
    local slot = wanted.info and wanted.info.slot or now and now.slot
    local own = script()
    if own.leave then own.leave(wait) end
    quiet(where)
    local ok, before = Lens.saves.restore(id, where)
    -- Also if that failed: everything is as before then, and the player should not be left in the menu.
    local hint = load(slot)
    if not ok then error(before, 0) end
    return wanted, hint
  end)
end

function saves.reload(done)
  run(done, function()
    local own = script()
    if not own.load then error('there is no script for the saves of this game', 0) end
    local now = current(details())
    if not now then error('no save is being played', 0) end
    if own.leave then own.leave(wait) end
    quiet(place())
    own.load(now.slot, wait)
    return true
  end)
end

return saves
