-- L lists the textures the game has loaded, K tells about the asset selected on the page "Game assets".
-- That page shows the assets with pictures. In a script you find them by class and name, as here.

local word = ''            -- lists only names with this word in them; '' lists all
local unityClass = 'UnityEngine.Texture2D'  -- or UnityEngine.Material, .Mesh, .AudioClip, .Sprite ...
local unrealClass = 'Engine.Texture2D'      -- or Engine.MaterialInterface, .StaticMesh, .SoundBase ...
local most = 50            -- lines in the log
local listKey, selectedKey = 'L', 'K'

local unreal = pcall(Lens.class, 'Engine.Actor') -- the engines have different classes

-- Unreal: the path, which loads the asset at any time with KismetSystemLibrary.LoadAsset_Blocking(path).
-- Unity: only the name, as the engine has no path for what is loaded.
local function nameOf(asset)
  if unreal then return Lens.class('Engine.KismetSystemLibrary').GetPathName(asset) end
  return asset.name
end

-- In Unity, Lens.instances() finds only what is in the scene, which assets are not.
local function loaded()
  if unreal then return Lens.instances(Lens.class(unrealClass)) end
  return Lens.class('UnityEngine.Resources')['FindObjectsOfTypeAll(Type)'](Lens.typeof(Lens.class(unityClass)))
end

local function list()
  local names = {}
  for _, asset in pairs(loaded()) do
    local name = nameOf(asset)
    if name:lower():find(word:lower(), 1, true) then names[#names + 1] = name end
  end
  table.sort(names)
  for i = 1, math.min(#names, most) do print(names[i]) end
  print(string.format('%d found, %d shown', #names, math.min(#names, most)))
end

function onEnable()
  Lens.onKey(listKey, list)
  Lens.onKey(selectedKey, function()
    local asset = Lens.selected() -- whatever is selected in the panel, also objects of the scene
    if not asset then return print('nothing is selected in the panel') end
    print(nameOf(asset), Lens.classof(asset))
  end)
end
