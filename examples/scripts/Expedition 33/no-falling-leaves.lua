-- Hides the leaves that drift around the player in Lumiere.

local hidden = {}

function onEnable()
  for _, leaves in ipairs(Lens.instances(Lens.class('BP_PlayerAmbientParticlesLeaves_C'))) do
    leaves:SetActorHiddenInGame(true)
    hidden[#hidden + 1] = leaves
  end
  print(#hidden, 'hidden')
end

function onDisable()
  for _, leaves in ipairs(hidden) do
    pcall(function() leaves:SetActorHiddenInGame(false) end)
  end
end
