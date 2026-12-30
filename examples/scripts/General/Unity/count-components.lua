-- Lists the components that the scene has most of.

local counts, names = {}, {}
for _, c in ipairs(Lens.instances(Lens.class('UnityEngine.Component'))) do
  local name = tostring(Lens.classof(c))
  if not counts[name] then names[#names + 1] = name end
  counts[name] = (counts[name] or 0) + 1
end

table.sort(names, function(a, b) return counts[a] > counts[b] end)
for i = 1, math.min(15, #names) do print(counts[names[i]] .. ' x ' .. names[i]) end
