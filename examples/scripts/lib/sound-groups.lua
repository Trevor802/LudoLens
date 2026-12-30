-- Finds the one of the game's volume groups that is meant for effects, for game-sounds.lua: pick(names, wanted) returns its
-- place in the list. What all sounds go through is the second choice.
local likely = { '^sfx$', '^effects?$', '^sound ?effects?$', '^fx$', 'sfx', 'effect', 'sound', '^fx', 'master', 'main' }
local never = { 'music', 'voice', 'dialog', 'mute', 'ui' }

return function(names, wanted)
  if wanted then
    for i, name in ipairs(names) do if name:lower() == wanted:lower() then return i end end
    return nil, 'the game has no group ' .. wanted .. ', only: ' .. table.concat(names, ', ')
  end
  for _, pattern in ipairs(likely) do
    for i, name in ipairs(names) do
      local short, good = name:lower():match('([^/]*)$'), true
      for _, bad in ipairs(never) do if short:find(bad, 1, true) then good = false end end
      if good and short:find(pattern) then return i end
    end
  end
end
