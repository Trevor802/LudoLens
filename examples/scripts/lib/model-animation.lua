-- Plays the animations of a model from model-files.lua:
-- local player = require('model-animation')(model, show, clock)
--
-- show(i, node, changed)     puts node i of model.nodes where node.translation, .rotation and .scale say; `changed` has those
--                            of the three names that are new
-- clock()                    the time in seconds; that of the game stands still when the game does
--
-- player.names               the animations
-- player:play(which, options)   by name or number, nil: the first; options.loop = false plays it once, options.speed = 2 twice as fast.
--                            Returns false if there is none like that
-- player:at(which, time)     shows one moment, and leaves it at that
-- player:stop()              everything stays where it is
-- It also stops when show() fails, as when the model is gone.

-- Between two rotations, the shorter way round.
local function turn(a, i, j, f, out)
  local x, y, z, w, x2, y2, z2, w2 = a[i + 1], a[i + 2], a[i + 3], a[i + 4], a[j + 1], a[j + 2], a[j + 3], a[j + 4]
  local dot, sign = x * x2 + y * y2 + z * z2 + w * w2, 1
  if dot < 0 then dot, sign = -dot, -1 end
  local p, q = 1 - f, f
  if dot < 0.9995 then
    local angle = math.acos(dot)
    local by = 1 / math.sin(angle)
    p, q = math.sin(p * angle) * by, math.sin(q * angle) * by
  end
  q = q * sign
  x, y, z, w = x * p + x2 * q, y * p + y2 * q, z * p + z2 * q, w * p + w2 * q
  local long = 1 / (x * x + y * y + z * z + w * w) ^ 0.5
  out[1], out[2], out[3], out[4] = x * long, y * long, z * long, w * long
end

local function sample(channel, time, out)
  local times, values, width = channel.times, channel.values, channel.width
  local count, k = #times, channel.at or 1
  if times[k] > time then k = 1 end
  if k + 8 < count and times[k + 8] <= time then   -- far away: halve the rest until it is found
    local high = count
    while k < high do
      local middle = (k + high + 1) // 2
      if times[middle] <= time then k = middle else high = middle - 1 end
    end
  else while k < count and times[k + 1] <= time do k = k + 1 end end
  channel.at = k
  local cubic = channel.how == 'CUBICSPLINE'
  local each = cubic and 3 * width or width
  local i = (k - 1) * each + (cubic and width or 0)
  if k == count or time <= times[k] or channel.how == 'STEP' then
    for n = 1, width do out[n] = values[i + n] end
    return
  end
  local span = times[k + 1] - times[k]
  local f, j = (time - times[k]) / span, i + each
  if cubic then
    local f2, f3, long = f * f, f * f * f, 0
    for n = 1, width do
      out[n] = (2 * f3 - 3 * f2 + 1) * values[i + n] + span * (f3 - 2 * f2 + f) * values[i + width + n] +
        (3 * f2 - 2 * f3) * values[j + n] + span * (f3 - f2) * values[j - width + n]
      long = long + out[n] ^ 2
    end
    if width == 4 then for n = 1, 4 do out[n] = out[n] / long ^ 0.5 end end
  elseif width == 4 then turn(values, i, j, f, out)
  else for n = 1, 3 do out[n] = values[i + n] + (values[j + n] - values[i + n]) * f end end
end

return function(model, show, clock)
  local player = { names = {} }
  local nodes, timer = {}, nil
  for i, animation in ipairs(model.animations) do player.names[i] = animation.name end
  for i in ipairs(model.nodes or {}) do nodes[i] = {} end

  function player:stop()
    if timer then timer.destroy() timer = nil end
  end

  local all = { translation = true, rotation = true, scale = true }

  local function find(which)
    for _, a in ipairs(model.animations) do if a.name == which then return a end end
    return model.animations[which or 1]
  end

  local function rest(animation)   -- what this animation leaves alone goes back to where it was
    for i, node in ipairs(model.nodes) do
      local fixed = animation.fixed[i] or {}
      for kind in pairs(all) do nodes[i][kind] = table.move(fixed[kind] or node[kind], 1, 4, 1, {}) end
    end
  end

  function player:at(which, time)
    local animation = find(which)
    if not animation then return false end
    self:stop()
    rest(animation)
    for _, channel in ipairs(animation.channels) do sample(channel, time, nodes[channel.node][channel.kind]) end
    for i, node in ipairs(nodes) do show(i, node, all) end
    return true
  end

  function player:play(which, options)
    local animation = find(which)
    if not animation then return false end
    self:stop()
    local loop, speed = not options or options.loop ~= false, options and options.speed or 1
    local changed = {}
    rest(animation)
    for i in ipairs(nodes) do changed[i] = all end
    local start = clock()
    local function update()
      local time, over = (clock() - start) * speed, false
      if time < 0 then start, time = clock(), 0 end   -- the clock may begin again in a new level
      if animation.duration <= 0 then time, over = 0, true
      elseif loop then time = time % animation.duration
      elseif time >= animation.duration then time, over = animation.duration, true end
      for _, channel in ipairs(animation.channels) do
        sample(channel, time, nodes[channel.node][channel.kind])
        local c = changed[channel.node]
        if not c then c = {} changed[channel.node] = c end
        c[channel.kind] = true
      end
      for i, c in pairs(changed) do show(i, nodes[i], c) end
      if next(changed) and changed[next(changed)] == all then changed = {} end   -- only at the beginning
      if over then self:stop() end
    end
    update()
    if animation.duration <= 0 or #animation.channels == 0 then return true end
    timer = createTimer()
    timer.Interval = 5   -- once for each frame
    timer.OnTimer = function()
      if not pcall(update) then self:stop() end
    end
    return true
  end

  return player
end
