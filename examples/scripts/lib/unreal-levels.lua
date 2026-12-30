-- require('unreal-levels')(f) calls f() now and whenever a level has been loaded, until the script stops.

-- Which levels there are now. If the same map is loaded again, they have the same names, but its GameState has a new one.
local function levels(worlds)
  local list = {}
  for _, world in ipairs(worlds) do
    list[#list + 1] = tostring(world.GameState)   -- an error if the world is gone
    for _, level in pairs(world.Levels) do list[#list + 1] = tostring(level) end
  end
  return table.concat(list, ' ')
end

return function(loaded)
  local worlds, before = {}, nil
  local timer = createTimer()
  timer.Interval = 500
  timer.OnTimer = function()
    local ok, now = pcall(levels, worlds)
    if not ok or now == '' then
      worlds, before = Lens.instances(Lens.class('Engine.World')), nil
      ok, now = pcall(levels, worlds)
    end
    if not ok or now == before then return end
    before = now
    loaded()
  end
end
