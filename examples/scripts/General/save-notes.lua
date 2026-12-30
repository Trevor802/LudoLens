-- Notes that belong to the save you are playing: each save has its own, and they go back with it. Shows how a mod keeps data with Lens.data.

-- This table is written when the game saves and changes when the game loads another save, like the game's own progress.
-- It can hold numbers, texts, true, false, and tables of these.
local data = Lens.data({ text = '', visits = 0 }, function(data)
  -- Runs each time a save was loaded and one can play: the place to put back what a mod has built.
  data.visits = data.visits + 1
  print('This save was loaded ' .. data.visits .. ' times with these notes: ' .. data.text)
end)

function onDraw()
  data.text = ImGui.InputText('Notes', data.text)
  ImGui.Text('Loaded: ' .. data.visits .. ' times')
end
