-- Particles of your own: many small pictures that fly, fade and always face the camera.
-- local particles = require('particles')
-- local smoke, problem = particles.start({ at = hit.point, rate = 20, life = { 1, 2 }, size = { 0.2, 1 } })    nil and the reason if it cannot
-- smoke.stop()          nothing new comes out; what is there goes on to its end
-- smoke.remove()        gone at once
-- smoke.playing()
-- smoke.at = { x, y, z }     moves the place that new ones come out of
-- particles.close()     removes all of them. Call it in onDisable
--
-- Where:    at, or `on` for an object that they come out of. radius: how far from there they begin
-- How many: rate, for each second; burst, at once; seconds, after which it stops; most, 300 at a time
-- How:      speed, direction { x, y, z }, spread in degrees around it; 180: to all sides.   gravity: how much faster downward each
--           second, less than 0: they rise.   drag: 1 takes most of the speed away in a second.   spin, in degrees for each second
-- Looks:    picture, a PNG file, nil: a soft dot.   size and colour from the beginning to the end of a life: size = { 0.2, 1 },
--           colour = { { 1, 0.8, 0.2 }, { 1, 0, 0, 0 } }: red, green, blue, and how solid, 0 to 1. Lists can have more than two.
--           glow = true: adds light to what is behind it, for fire and sparks; Unreal and some games of Unity only make it brighter
--           closer: how far they are moved towards the camera, so that the ground does not hide them. Games in 2D may need more
-- life, speed and spin can be { least, most }. Lengths are metres in Unity and centimetres in Unreal.
--
-- Each is moved by this script, so hundreds are fine and thousands are slow. They pass through walls.

local unity = pcall(Lens.class, 'UnityEngine.Object')
local by = require(unity and 'unity-particles' or 'unreal-particles')
local png = require('png')
local metre = unity and 1 or 100
local usual = {
  rate = 0, burst = 0, most = 300, life = 1, speed = metre, spread = 20, gravity = 0, drag = 0, spin = 0, radius = 0,
  direction = unity and { 0, 1, 0 } or { 0, 0, 1 }, size = 0.2 * metre, closer = 0.1 * metre, colour = { { 1, 1, 1, 1 }, { 1, 1, 1, 0 } },
}
local more = { at = 1, on = 1, seconds = 1, picture = 1, glow = 1 }
local particles, all, timer, dot = {}, {}, nil, nil
local steps = 10   -- how many colours there are in a life, where each needs a material
local random, sin, cos, rad = math.random, math.sin, math.cos, math.rad

local function place(p) return { p.x or p.X or p[1], p.y or p.Y or p[2], p.z or p.Z or p[3] } end
local function between(v) return type(v) == 'table' and v[1] + (v[2] - v[1]) * random() or v end

-- What a list of values is at `t`, from 0 to 1.
local function along(list, t)
  local x = t * (#list - 1)
  local i = math.min(#list - 1, x // 1 | 0)
  return list[i + 1], list[i + 2] or list[i + 1], x - i
end

local function picture(file)
  if file then
    local f = io.open(file, 'rb')
    if not f then return nil, 'cannot open ' .. file end
    local bytes = f:read('a')
    f:close()
    return bytes
  end
  dot = dot or png(64, 64, function(x, y)
    local d = ((x - 31.5) ^ 2 + (y - 31.5) ^ 2) ^ 0.5 / 31.5
    local a = math.max(0, 1 - d)
    return 255, 255, 255, (a * a * (3 - 2 * a) * 255) // 1 | 0
  end)
  return dot
end

-- A direction within `spread` degrees of `d`.
local function scatter(d, spread)
  local z = 1 - random() * (1 - cos(rad(spread)))
  local turn, r = random() * 2 * math.pi, (1 - z * z) ^ 0.5
  local a = math.abs(d[1]) < 0.9 and { 1, 0, 0 } or { 0, 1, 0 }
  local u = { d[2] * a[3] - d[3] * a[2], d[3] * a[1] - d[1] * a[3], d[1] * a[2] - d[2] * a[1] }
  local long = (u[1] ^ 2 + u[2] ^ 2 + u[3] ^ 2) ^ 0.5
  for i = 1, 3 do u[i] = u[i] / long end
  local v = { d[2] * u[3] - d[3] * u[2], d[3] * u[1] - d[1] * u[3], d[1] * u[2] - d[2] * u[1] }
  local p, q = r * cos(turn), r * sin(turn)
  return d[1] * z + u[1] * p + v[1] * q, d[2] * z + u[2] * p + v[2] * q, d[3] * z + u[3] * p + v[3] * q
end

function particles.start(options)
  local o = {}
  for k, v in pairs(usual) do o[k] = v end
  for k, v in pairs(options or {}) do
    if usual[k] == nil and not more[k] then error('there is no option ' .. tostring(k), 2) end
    o[k] = v
  end
  if (o.at == nil) == (o.on == nil) then error('give either at or on', 2) end
  if o.rate <= 0 and o.burst <= 0 then error('give rate or burst', 2) end
  local d = place(o.direction)
  local long = (d[1] ^ 2 + d[2] ^ 2 + d[3] ^ 2) ^ 0.5
  if long == 0 then error('the direction must not be zero', 2) end
  for i = 1, 3 do d[i] = d[i] / long end
  local sizes = type(o.size) == 'table' and o.size or { o.size, o.size }
  if #sizes == 1 then sizes = { sizes[1], sizes[1] } end
  local colours = type(o.colour[1]) == 'table' and o.colour or { o.colour, o.colour }
  if #colours == 1 then colours = { colours[1], colours[1] } end
  o.most = math.min(2000, o.most)

  local function colourAt(t)
    local a, b, f = along(colours, t)
    local r = {}
    for i = 1, 4 do r[i] = (a[i] or 1) + ((b[i] or 1) - (a[i] or 1)) * f end
    return r
  end
  local shades = {}
  for i = 1, steps do shades[i] = colourAt((i - 0.5) / steps) end

  local bytes, problem = picture(o.picture)
  if not bytes then return nil, problem end
  local at = o.at and place(o.at)
  local ok, show, why = pcall(function()
    at = at or by.placeOf(o.on)
    return by.make(bytes, at, shades, o)
  end)
  if not ok or not show then return nil, tostring(ok and why or show) end

  local one, list, owed, begun = { at = at }, {}, o.burst, by.clock()
  local last, stopped, up = begun, false, unity and 2 or 3

  local function add()
    local s = between(o.speed)
    local x, y, z = scatter(d, o.spread)
    local p = { age = 0, life = math.max(0.01, between(o.life)), vx = x * s, vy = y * s, vz = z * s, angle = random() * 360, spin = between(o.spin), x = one.at[1], y = one.at[2], z = one.at[3] }
    if o.radius > 0 then
      local a, b, c = scatter({ 0, 0, 1 }, 180)
      local r = o.radius * random() ^ (1 / 3)
      p.x, p.y, p.z = p.x + a * r, p.y + b * r, p.z + c * r
    end
    if o.spin ~= 0 and random() < 0.5 then p.spin = -p.spin end
    list[#list + 1] = p
  end

  function one.update()
    local now = by.clock()
    local step = now - last
    if step < 0 then begun, step = now, 0 end   -- the clock may begin again in a new level
    last, step = now, math.min(step, 0.1)
    if o.on and not stopped then
      local there, p = pcall(by.placeOf, o.on)
      if there then one.at = p else stopped = true end
    end
    if o.seconds and now - begun >= o.seconds then stopped = true end
    if stopped then owed = 0 else owed = owed + o.rate * step end
    local keep, pull = {}, math.exp(-o.drag * 2 * step)
    for _, p in ipairs(list) do
      p.age = p.age + step
      if p.age < p.life then
        if up == 2 then p.vy = p.vy - o.gravity * step else p.vz = p.vz - o.gravity * step end
        p.vx, p.vy, p.vz = p.vx * pull, p.vy * pull, p.vz * pull
        p.x, p.y, p.z, p.angle = p.x + p.vx * step, p.y + p.vy * step, p.z + p.vz * step, p.angle + p.spin * step
        keep[#keep + 1] = p
      end
    end
    list = keep
    while owed >= 1 do
      owed = owed - 1
      if #list < o.most then add() end
    end
    if o.rate <= 0 then stopped = true end

    -- Four corners for each, sorted by the colour they have at this age.
    local right, above = by.facing()
    local ox = at[1] + (right[2] * above[3] - right[3] * above[2]) * o.closer
    local oy = at[2] + (right[3] * above[1] - right[1] * above[3]) * o.closer
    local oz = at[3] + (right[1] * above[2] - right[2] * above[1]) * o.closer
    local corners, form, pack = {}, by.corners, string.pack
    for i = 1, steps do corners[i] = {} end
    for _, p in ipairs(list) do
      local t = p.age / p.life
      local a, b, f = along(sizes, t)
      local h, angle = (a + (b - a) * f) / 2, rad(p.angle)
      local c, s = cos(angle) * h, sin(angle) * h
      local ax, ay, az = right[1] * c + above[1] * s, right[2] * c + above[2] * s, right[3] * c + above[3] * s
      local bx, by_, bz = above[1] * c - right[1] * s, above[2] * c - right[2] * s, above[3] * c - right[3] * s
      local x, y, z = p.x - ox, p.y - oy, p.z - oz
      local group = corners[math.min(steps, (t * steps) // 1 + 1 | 0)]
      group[#group + 1] = pack(form, x - ax - bx, y - ay - by_, z - az - bz, x + ax - bx, y + ay - by_, z + az - bz, x + ax + bx, y + ay + by_, z + az + bz, x - ax + bx, y - ay + by_, z - az + bz)
    end
    show.draw(corners)
    return #list > 0 or not stopped
  end
  one.remove = show.remove
  function one.stop() stopped = true end

  local drawn, trouble = pcall(one.update)
  if not drawn then pcall(show.remove) return nil, trouble end
  all[one] = true
  if not timer then
    timer = createTimer()
    timer.Interval = 5   -- once for each frame
    timer.OnTimer = function()
      for each in pairs(all) do
        local fine, alive = pcall(each.update)   -- fails when the level is gone, and this with it
        if not fine or not alive then all[each] = nil pcall(each.remove) end
      end
      if not next(all) then timer.destroy() timer = nil end
    end
  end

  local effect = setmetatable({}, { __newindex = function(t, k, v)
    if k ~= 'at' then return rawset(t, k, v) end
    one.at = place(v)
  end })
  function effect.playing() return all[one] ~= nil end
  function effect.stop() one.stop() end
  function effect.remove()
    if all[one] then all[one] = nil pcall(one.remove) end
  end
  return effect
end

function particles.close()
  for one in pairs(all) do pcall(one.remove) end
  all = {}
  if timer then timer.destroy() timer = nil end
  pcall(by.close)
end

return particles
