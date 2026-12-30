-- local name, all, sure = require('unreal-textures')(material): which texture of a material has the colours, and all it has.
-- `name` is nil if there is none; `sure` tells whether the names say so, or it is only what is left.

-- The names of all parameters of a material, of any kind. The engine keeps them in several places.
local function parameterNames(material)
  local names, seen = {}, {}
  local function add(name)
    name = tostring(name)
    if not seen[name] then seen[name] = true; names[#names + 1] = name end
  end
  local m = material
  while m do   -- an instance has only what it changes; the rest is in its parent
    pcall(function() for _, v in pairs(m.TextureParameterValues) do add(v.ParameterInfo.Name) end end)
    local ok, parent = pcall(function() return m.Parent end)
    m = ok and parent or nil
  end
  pcall(function()   -- Unreal 4.25 to 4.27
    for _, entry in pairs(material:GetBaseMaterial().CachedExpressionData.Parameters.RuntimeEntries) do
      for _, info in pairs(entry.ParameterInfos) do add(info.Name) end
    end
  end)
  for _, name in ipairs { 'BaseColorTexture', 'NormalTexture', 'Diffuse', 'BaseColor', 'Base Color', 'Albedo', 'Color', 'Texture' } do add(name) end
  return names
end

-- Its textures and which of them has the colours, judging by the names. Others hold bumps, roughness and so on.
return function(material)
  local best, most, found = nil, 0, {}
  for _, name in ipairs(parameterNames(material)) do
    local texture = material:K2_GetTextureParameterValue(name)
    if texture then   -- nil: the parameter is a number, for example
      found[#found + 1] = name
      local function has(text, words)
        for _, word in ipairs(words) do if text:find(word) then return true end end
      end
      local n = name:lower()
      local file = tostring(texture):lower():match('^%S+')
      local score = 1
      if has(n, { 'diffuse', 'albedo', 'base ?_?colou?r' }) then score = 4 elseif has(n, { 'colou?r' }) then score = 2 end
      if has(file, { '_c$', '_d$', '_bc$', '_diff$', '_diffuse$', '_albedo$', '_basecolor$' }) then score = score + 2 end
      if has(n, { 'normal', 'rough', 'metal', 'spec', 'mask', 'noise', 'emissi', 'alpha', 'occlusion', 'height', 'detail', '^ao$', '^orm$', '^n$' }) then score = 0 end
      if score > most then best, most = name, score end
    end
  end
  return best, found, most > 1
end
