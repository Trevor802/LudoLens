-- C remembers the object under the mouse, V puts a copy where the mouse points.
-- The copies disappear when the script stops.

local Object = Lens.class('UnityEngine.Object')
local original
local copies = {}

function onEnable()
  Lens.onKey('C', function(hit)
    if not hit then return end
    original = hit.object
    print('remembered:', original)
  end)
  Lens.onKey('V', function(hit)
    if not hit or not original then return end
    local copy = Object['Instantiate(Object)'](original)
    copy.transform.position = hit.point
    copies[#copies + 1] = copy
  end)
end

function onDisable()
  for _, copy in ipairs(copies) do pcall(Object['Destroy(Object)'], copy) end
end
