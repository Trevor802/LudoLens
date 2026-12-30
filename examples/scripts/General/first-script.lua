-- Start here: what a script consists of. Lists a few objects of the game.

-- Code outside of functions runs first. It is the place to look up classes.
-- pcall returns false where Lens.class finds nothing, instead of ending the script.
local unreal = pcall(Lens.class, 'Engine.Actor') -- the engines have different classes
local Thing = Lens.class(unreal and 'Engine.Actor' or 'UnityEngine.GameObject')

-- Runs when the script is ticked. What it prints goes to the log of the panel.
function onEnable()
  local all = Lens.instances(Thing)
  print(unreal and 'Unreal' or 'Unity', #all, 'objects')
  for i = 1, math.min(5, #all) do
    print(i, all[i])
  end
end

-- Runs when it is unticked. Put back here what you have changed.
function onDisable()
  print('stopped')
end

-- Try it: change the 5 to 10 and press Ctrl+S. The script runs again at once.
