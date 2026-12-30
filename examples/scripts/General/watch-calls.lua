-- Counts how often the game calls some functions. Shows hooks, arguments and results.

local unreal = pcall(Lens.class, 'Engine.Actor') -- the engines have different classes

-- Class and method. Find those of your game in the panel: Methods on the left.
local watched = unreal and {
  { 'Engine.KismetSystemLibrary', 'IsValid' },
  { 'Engine.Actor', 'K2_GetActorLocation' },
  { 'Engine.GameplayStatics', 'GetPlayerController' },
} or {
  { 'UnityEngine.GameObject', 'SetActive' },
}

local function watch(class, method)
  local count, total = 0, 0

  Lens.hook(Lens.class(class), method, {
    enter = function(call) -- before it runs; call.args[1] = value changes an argument
      count, total = count + 1, total + 1
      if total <= 3 then print(method, 'on', call.self, 'with', call.args[1]) end
    end,
    leave = function(call) -- after it has run; call.result = value changes the result
      if total <= 3 then print(method, 'returned', call.result) end
    end,
  })

  local timer = createTimer()
  timer.Interval = 1000
  timer.OnTimer = function()
    if count > 0 then print(method, count, 'calls in the last second') end
    count = 0
  end
end

function onEnable()
  for _, w in ipairs(watched) do watch(w[1], w[2]) end
  print('Listening. Nothing more here means that the game does not call them now: walk around or open a menu')
end

-- Hooks end together with the script.
