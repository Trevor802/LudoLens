-- Prints the Blueprint classes whose name contains the word below, also those the game has not loaded yet.
--
-- They come from the asset registry, the engine's list of the files of the game. Some games leave it out or shorten it.
-- Give one of the paths to load-and-spawn.lua. To see what a class has, load it, then search for it in the panel.

local word = 'enemy'
local most = 100

local Helpers = Lens.class('AssetRegistry.AssetRegistryHelpers')

-- The kind of asset is a name, and since Unreal 5.1 a path.
local function assets(registry, module, kind)
  local ok, found, list = pcall(registry.GetAssetsByClass, registry, kind, false)
  if not ok then found, list = registry:GetAssetsByClass({ PackageName = module, AssetName = kind }, false) end
  return found and list or {}
end

function onEnable()
  local registry = Helpers.GetAssetRegistry()
  local count, seen = 0, {}
  -- Games have one of the two or both, depending on how they were packaged.
  for _, kind in ipairs { 'Blueprint', 'BlueprintGeneratedClass' } do
    for _, asset in pairs(assets(registry, '/Script/Engine', kind)) do
      local name = asset.AssetName
      if name:lower():find(word:lower(), 1, true) then
        if name:sub(-2) ~= '_C' then name = name .. '_C' end     -- the class that is made from the Blueprint
        local path = asset.PackageName .. '.' .. name
        if not seen[path] then
          seen[path] = true
          count = count + 1
          if count <= most then print(path) end
        end
      end
    end
  end
  print(count .. ' Blueprints with "' .. word .. '" in their name')
end
