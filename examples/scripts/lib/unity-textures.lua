-- local name, all = require('unity-textures')(material): which texture of a material has the colours, and all it has.
-- `name` is nil if there is none.

-- The names of a material's textures, and the one that most likely has the colours. Others hold bumps, shine and so on.
return function(material)
  local names, seen = {}, {}
  local function add(name)
    if not seen[name] and material['HasProperty(String)'](material, name) then seen[name] = true; names[#names + 1] = name end
  end
  -- The usual names, as not every game can list them.
  for _, name in ipairs { '_BaseMap', '_BaseColorMap', '_MainTex', '_BaseTex', '_Albedo', '_AlbedoMap', '_Diffuse', '_DiffuseMap' } do add(name) end
  local ok, all = pcall(function() return material:GetTexturePropertyNames() end)
  if ok and all then for _, name in pairs(all) do add(name) end end
  local best, most = nil, 0
  for _, name in ipairs(names) do
    local n, score = name:lower(), 1
    for _, word in ipairs { 'base', 'albedo', 'diffuse', 'colo', 'main' } do
      if n:find(word, 1, true) then score = 3 end
    end
    for _, word in ipairs { 'normal', 'bump', 'rough', 'metal', 'spec', 'smooth', 'gloss', 'mask', 'noise', 'emissi', 'occlusion', 'height', 'parallax', 'detail', 'ramp', 'lightmap' } do
      if n:find(word, 1, true) then score = 0.5 end
    end
    if not material['GetTexture(String)'](material, name) then score = score / 10 end   -- there, but perhaps not used
    if score > most then best, most = name, score end
  end
  return best, names
end
