-- Shows the sticks and triggers of the gamepad here in the panel, and writes to the log which button is pressed.
-- For gamepads of the Xbox kind; others need Steam Input.

local buttons = {
  'PadA', 'PadB', 'PadX', 'PadY', 'PadLB', 'PadRB', 'PadLT', 'PadRT', 'PadUp', 'PadDown', 'PadLeft', 'PadRight', 'PadStart', 'PadBack',
  'PadLS', 'PadRS', 'PadLSUp', 'PadLSDown', 'PadLSLeft', 'PadLSRight', 'PadRSUp', 'PadRSDown', 'PadRSLeft', 'PadRSRight',
}

function onEnable()
  for _, button in ipairs(buttons) do
    -- { block = true } would keep a button from the game.
    Lens.onKey(button, function() print(button) end)
  end
end

function onDraw()
  local pad = Lens.gamepad()
  if not pad then
    ImGui.Text('No gamepad')
    return
  end
  ImGui.Text(string.format('Left stick: %.2f, %.2f', pad.leftX, pad.leftY))
  ImGui.Text(string.format('Right stick: %.2f, %.2f', pad.rightX, pad.rightY))
  ImGui.Text(string.format('Triggers: %.2f, %.2f', pad.leftTrigger, pad.rightTrigger))
end
