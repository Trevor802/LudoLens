-- Checks whether characters move as in their files: puts each one into an empty room, compares its bones while every animation
-- plays, takes pictures, and goes back to the game. Starts at once; the log says what passed.
-- For trying out unreal-characters.lua in a game or a version of the engine where nobody has used it yet.
-- That may crash the game, so save first. Start it when the player can move: while a film plays, the game keeps the view.
--
-- The result and the pictures are in the folder for temporary files: ludolens-test-<game>-<version of the engine>...

local files = {   -- GLB files with bones and animations
  Lens.assets .. '/General/model.glb',
}
local most = 1          -- how far a bone may be from where the file has it, in centimetres
local moments = 3       -- how often to compare while an animation plays
local pictures = true

local System = Lens.class('Engine.KismetSystemLibrary')
local rooms, models, characters = require('unreal-room'), require('unreal-models'), require('unreal-characters')
local readModel, animate = require('model-files'), require('model-animation')
local version = tostring(System.GetEngineVersion()):match('^%d+%.%d+') or 'unknown'
local base = (os.getenv('TEMP') or '.'):gsub('\\', '/') .. '/ludolens-test-' .. System.GetGameName():gsub('[^%w_-]', '_') .. '-' .. version
local lines, room, actor, timer = {}, nil, nil, nil

local function say(text)
  print(text)
  lines[#lines + 1] = text
  local f = io.open(base .. '.txt', 'w')   -- each time, so that it is there after a crash
  if f then f:write(table.concat(lines, '\n'), '\n') f:close() end
end

-- Where a point is after what a node does, and all nodes above it.
local function place(nodes, now, i)
  local x, y, z = 0, 0, 0
  while i do
    local n = now[i]
    local t, r, s = n.translation, n.rotation, n.scale
    local px, py, pz = x * s[1], y * s[2], z * s[3]
    local a, b, c, w = r[1], r[2], r[3], r[4]
    local u, v, q = 2 * (b * pz - c * py), 2 * (c * px - a * pz), 2 * (a * py - b * px)
    x, y, z = px + w * u + b * q - c * v + t[1], py + w * v + c * u - a * q + t[2], pz + w * q + a * v - b * u + t[3]
    i = nodes[i].parent
  end
  return x, y, z
end

-- The largest distance between the bones of the engine and those of the file at the same time, and which bone it is.
local function compare(component, model, number)
  local now, time = {}, component:GetPosition()
  animate(model, function(i, node) now[i] = node end, function() return 0 end):at(number, time)
  local worst, which, extra = 0, 'none', component:GetNumBones() - #model.nodes   -- there may be one more at the beginning
  for i in ipairs(model.nodes) do
    local name = component:GetBoneName(i - 1 + extra)
    local p = component:GetSocketTransform(name, 2).Translation   -- 2: as seen from the component
    local x, y, z = place(model.nodes, now, i)
    local far = ((p.X - x) ^ 2 + (p.Y - y) ^ 2 + (p.Z - z) ^ 2) ^ 0.5
    if not (far <= worst) then worst, which = far, tostring(name) end
  end
  return worst, which, time
end

-- What happens, one step after another. coroutine.yield(seconds) lets the game go on for that long.
local function run()
  local problem
  room, problem = rooms.open()
  if not room then return say('FAILED: ' .. problem) end
  coroutine.yield(3)   -- until the game has got used to the light
  local passed, all = 0, 0
  for f, file in ipairs(files) do
    local short, good = file:match('[^/\\]*$'), true
    all = all + 1
    local function bad(text) good = false say('  WRONG: ' .. text) end
    say(short)
    local model, wrong = readModel(file, characters.options)
    if not model or not model.nodes or #model.animations == 0 then bad(wrong or 'it has no bones that move')
    else
      local player
      actor, player = models.make(file, room.at, 1, 90, room.near)
      local ok, component = pcall(function() return actor.SkeletalMeshComponent end)
      if not ok or not component or not player then bad('it is not a character here; the log says why')
      else
        component.VisibilityBasedAnimTickOption = 0   -- 0: moves the bones even if the game shows something else
        for number, animation in ipairs(model.animations) do
          player:play(number)
          local before
          for moment = 1, moments do
            coroutine.yield(math.max(0.25, animation.duration / (moments + 1)))
            local far, bone, time = compare(component, model, number)
            say(('  %s at %.2f s: %.2f cm at most, %s'):format(animation.name, time, far, bone))
            if not (far <= most) then bad('a bone is somewhere else') end
            if time == before then bad('the time of the animation stands still') end
            before = time
            if moment == 2 and pictures then
              if not component:WasRecentlyRendered(0.5) then bad('it cannot be seen') end
              System.ExecuteConsoleCommand(room.near, ('HighResShot 1280x720 filename="%s-%d-%d.png"'):format(base, f, number), nil)
              coroutine.yield(0.5)
            end
          end
        end
      end
      if actor then models.take(actor) actor = nil end
      coroutine.yield(0.25)
    end
    if not room:inside() then bad('the game took the view back') end
    if good then passed = passed + 1 end
    say(good and '  passed' or '  FAILED')
  end
  say(('%s: %d of %d passed with Unreal %s'):format(passed == all and 'PASSED' or 'FAILED', passed, all, version))
end

local function leave()
  if timer then timer.destroy() timer = nil end
  if actor then models.take(actor) actor = nil end
  if room then room:close() room = nil end
end

function onEnable()
  say('testing in ' .. System.GetGameName() .. ', Unreal ' .. tostring(System.GetEngineVersion()))
  local steps, wait = coroutine.create(run), 0
  timer = createTimer()
  timer.Interval = 50
  timer.OnTimer = function()
    if os.clock() < wait then return end
    local ok, seconds = coroutine.resume(steps)
    if not ok then say('FAILED: ' .. tostring(seconds)) end
    if coroutine.status(steps) == 'dead' then return leave() end
    wait = os.clock() + seconds
  end
end

function onDisable() leave() end
