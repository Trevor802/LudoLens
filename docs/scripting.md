# Scripting

English | [简体中文](scripting.zh-CN.md)

Scripts are written in Lua and live in `bin\scripts\` as `.lua` files. Switch to the “Scripts & mods” page at the top of the panel and tick a file to run it; saving the file while it runs loads it again. Output and errors go to the Log panel, errors with file name and line number. They are also written to `bin\logs\<game>.log`, so you can still read them after a crash.

- If the new version has a syntax error, it is not loaded and the previous version keeps running.
- If the new version fails as soon as it runs, the script stops. Fix it and save, and it runs again.
- Ticks are remembered per game: the script starts by itself the next time you inject, until you untick it. When the game is started from `LudoLens.exe`, scripts run right at its start; the same things need care as for [mods](#mods).
- When a script stops or is loaded again, its hooks and timers are removed automatically, but **the script itself has to undo the changes it made to the game**; see `onDisable` below.
- If a script gets stuck in an endless loop, the game freezes but the panel still works: untick the script, and it is stopped by force after about a second.

## Script folders

The “Scripts” list shows the folders in `bin\scripts\`. The search box above it looks in file names, folders and descriptions; you can type several words, and all of them must match. The search box of the “Mods” list looks in names, descriptions and authors.

| Folder | Contents |
|---|---|
| `General` | Scripts for any game; those in `Unity` and `Unreal` are for one engine only |
| The name of a game, such as `Expedition 33` | Scripts for this game. The name has to match the Steam install folder or the game's program; case, spaces and punctuation do not matter. The folder of the current game is marked “this game” and comes first |
| `lib` | Modules for `require`; not listed |

You can make, move and rename folders yourself. “New script” puts the script into the folder of the current game, and makes the folder if there is none. The comment in the first line of a script is shown after its name as a description. After you click “Delete” and confirm, the script is stopped first (`onDisable` runs as usual), then the file goes to the recycle bin, from where you can restore it.

If you are new to this, start with `General/first-script.lua`, then `slow-motion.lua` (reading and writing values), `game-speed.lua` (your own interface and settings), `object-info.lua` (clicks), `camera-position.lua` (timers and calling methods) and `watch-calls.lua` (hooking functions).

You can edit the scripts that come with LudoLens. An update only replaces those you have not changed; changed ones are kept, and deleted ones do not come back. The originals are in [examples/scripts/](../examples/scripts/).

## Structure of a script

Please use this structure for scripts that you share. Both functions are optional, and both run on the main thread:

```lua
local Time = Lens.class('UnityEngine.Time')
local before

function onEnable()        -- when the script is ticked
  before = Time.timeScale
  Time.timeScale = 0.5
end

function onDisable()       -- when it is unticked
  Time.timeScale = before
end
```

- Code outside the functions runs first and is the place to look up classes and write settings. Changes to the game, hooks and timers belong in `onEnable`.
- `onDisable` of the old version also runs when you save a change, delete the script file or unload the panel. It does not run when the game is simply closed.
- If `onEnable` fails, the script stops, and `onDisable` does not run.
- The hooks of the script are still in place while `onDisable` runs. If a hook changes a value that you want to restore, remove the hook first.
- `onDisable` has to finish within about two seconds; timers and `queue` calls made in it no longer run. If the game is frozen, it is skipped, and the Log says so.
- Do not write these two as `local function` in Lua, or they will not be found.

## Editor

Click “Edit” next to a script, or make a new one, to open it in the editor on the right. Underlined file names in the AI chat can be clicked, too. Several files can be open at once, each in its own tab; a dot marks unsaved changes. You can also use another editor: if there are no unsaved changes, the built-in one loads the new contents by itself, otherwise it asks which version to keep.

| Key | What it does |
|---|---|
| Ctrl+S | Save; a running script is loaded again |
| F5 | Save and run |
| Ctrl+F | Find; Enter for the next match, Shift+Enter for the previous one, Esc to close |
| F3, Shift+F3 | Jump to the next or previous match in the code |
| Tab, Shift+Tab | Indent or unindent, also several selected lines |
| Ctrl+/ | Comment or uncomment |
| Ctrl+Z, Ctrl+Y | Undo, redo |

When a script fails, the line is marked in red. Click the error message at the top to jump there.

### Completion and parameter hints

As you type, a list of possible names appears. It comes from the running game:

| When you have typed | It lists |
|---|---|
| `Lens.` | The functions of LudoLens with descriptions; likewise for `string.`, `math.` and so on |
| `Lens.class('Pla` | Classes of the game, found without the namespace |
| `Player.` | Static fields and methods of the class |
| `player.`, `player:` | Fields, properties and methods of the object, inherited ones included; only methods after `:` |
| `Lens.hook(Player, '` | Methods that can be hooked; with parameter types if there are overloads |
| `call.self.`, `call.args[1].` | The object and the arguments in a hook callback |
| `require('` | The modules in `lib` that suit the current engine, and the functions in a module |

- `Tab` accepts the selected entry, `↑` and `↓` move, `Esc` closes the list; the mouse works, too. `Enter` also accepts after `.`, `:` and a quotation mark; in an ordinary word it still starts a new line, unless you have moved with the arrow keys.
- `Ctrl+Space` opens the list at any time. Pasting and moving the cursor do not open it.
- Choosing a method adds the parentheses and turns the `.` before it into `:`. While you write arguments, their types and names are shown above, with the current one highlighted.
- The editor works out the type of a variable from the code itself, for example from `Lens.class`, `Lens.instances`, fields, return values of methods, `for` loops and hook callbacks. It cannot tell what your own functions return; it then lists only the names that the script has already used with this variable.
- Blueprint classes in Unreal that are not loaded yet have no members to list. Try again once the game has loaded them.

## Console

The “Console” at the bottom of the panel runs one line of Lua, and also works while the “Inspect” page is open. Press Enter, and the result appears above the input box; the Log gets a copy:

```
> Lens.class('UnityEngine.Time').timeScale
1.0
```

The last 200 entries are kept; right-click to copy or clear them. Code that a connected AI runs in the console is shown here as well, with its results. Long results are shortened; the Log has all of it.

The console has the same [completion and parameter hints](#completion-and-parameter-hints) as the editor, and also knows global variables from earlier lines: after `H = Lens.class('Player')`, typing `H.` lists its members. `Tab` accepts and `Esc` closes the list; `Enter` always runs the line and never accepts an entry.

Without a list, the up and down arrows go through what you typed before; with a list, they move in it. Global variables stay (a `local` variable only lasts for its line) until you click “Reset”, which also stops endless loops, hooks and timers of the console.

## Classes

```lua
local Player = Lens.class('Game.Player')  -- the full name with the namespace; nested classes are Outer.Inner
Player.Instance            -- static fields and properties
Player.maxHealth = 200
Player.Spawn(3)            -- static methods, with a dot
Player('name')             -- makes an object and runs the constructor
Lens.instances(Player)     -- all instances, only for classes derived from UnityEngine.Object
Lens.typeof(Player)        -- the System.Type, as in go:GetComponent(Lens.typeof(Player)); in Unreal the class object, as in actor:K2_GetComponentsByClass(Lens.typeof(Mesh))
tostring(Player)           -- the full name
```

There is no need to type class names: right-click a class in the class list of the panel and choose “Copy name” or “Copy as Lens.class('…')”. Once a class is selected, the “Fields” tab lists the fields of its objects even if there are no instances; tick “Inherited” in the “Methods” tab to see all methods. Right-click one of them to copy its name; for methods there is also “Copy call”, which gives `Name(parameters, …)`. Add the object and `:` in front.

## Objects

```lua
local p = Lens.instances(Player)[1]
p.health = 100             -- fields and properties, inherited and private ones included
p:TakeDamage(5)            -- methods, with a colon
Lens.classof(p)            -- its class
tostring(p)                -- the same text as in the panel
p == q                     -- whether both are the same object
```

**Arrays and lists**: arrays of the game start at index 0.

| | How to write it |
|---|---|
| An element | `a[i]` |
| Length | `#a` |
| Going through it | `for i, x in pairs(a) do` |

You can also go through collections such as `List` this way if they have `Count` and an indexer; use `get_Item(i)` for a single element. `Lens.instances` returns an ordinary Lua table that starts at 1; use `ipairs`.

To pass an array, or to assign to a field that is one, write an ordinary list, and LudoLens makes a new array of it (a `TArray` in Unreal works the same way):

```lua
mesh.vertices = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } }   -- Vector3[]
mesh.triangles = { 0, 1, 2 }                                -- int[]
```

- For a lot of data, pass bytes instead, which is much faster: a string made with `string.pack` or the like, laid out as the elements are in memory. Each `Vector3`, for example, is three `f`. This only works for numbers and structs made of numbers. Note that a `Vector` is three `d` in Unreal 5 and three `f` in Unreal 4.
- A list must not have gaps (`nil`).
- Write assignments whose order matters on separate lines. Lua does not guarantee an order for `a.x, a.y = 1, 2`; in practice it often goes from right to left.

The game does not garbage-collect objects that a script holds. A Unity object can still be referenced after it is destroyed, but using it raises an error.

Overloads are chosen by the arguments. If the wrong one is chosen, name the parameter types; the namespace can be left out:

```lua
Mathf['Max(Single,Single)'](1, 2)
```

**`ref` and `out` parameters**: leave `out` parameters out and pass `ref` parameters as usual. Their results follow the return value in order; if the method returns nothing, they are all you get.

```lua
-- several return values
local ok, number = Lens.class('System.Int32').TryParse('42')            -- true, 42
local value, speed = Mathf.SmoothDamp(now, target, speed, 0.3)           -- speed is a ref parameter
```

If overloads differ only in `out` parameters, the one with fewer parameters is chosen. To use the other, name the types and put `&` after those passed by reference: `['Raycast(Vector3,Vector3,RaycastHit&)']`.

## Values

| C# | Lua |
|---|---|
| Integers | Integer; a `ulong` above 2^63 shows as a negative number |
| Floating point | Float |
| `bool`, `string` | The same value |
| `null` | `nil` |
| `char` | Number; a single character can be passed as well |
| Enum | Number; the name of a member can be passed as well, such as `'Ground'` |
| Struct | A table `{x = 1, y = 2, z = 3}`; `{1, 2, 3}` can be passed as well |
| Other reference types | Object |

Structs are copies, so write them back after a change:

```lua
local pos = t.position
pos.y = pos.y + 1
t.position = pos           -- t.position.y = 5 has no effect
```

When you pass a struct, give all of its fields. Only fields of a reference type can be left out, which means `null`.

## Hooks

```lua
local hook = Lens.hook(Player, 'TakeDamage', {
  enter = function(call)   -- before the method runs
    print(call.self)       -- the object, nil for static methods
    call.args[1] = 0       -- changes the first argument
  end,
  leave = function(call)   -- after the method has returned; not when it throws
    call.result = 1        -- changes the return value
  end,
})
hook.remove()
```

Note that arguments are numbered from 1. If you only care about the call, pass a function instead of the table; it acts as `enter`. Name the parameter types if there are overloads.

- `enter` and `leave` get the same `call`, so you can store your own data in it.
- For `ref`/`out` parameters, you see and change the variable they point to.
- Calling the hooked method inside a handler does not enter the handler again.
- The original method cannot be skipped.
- Each call costs about 0.01 ms more, so do not hook methods that are called many thousands of times per frame.
- As with monitoring: calls that were inlined by the compiler are not seen, and methods that are too short cannot be hooked.

## Events

Use `Lens.on` to listen to events of game objects, such as a click on a button. It adds a listener to the event of this very object, just like the game's own code, so it fires no matter whether the button was pressed with mouse, gamepad or keyboard:

```lua
-- Unity
local click = Lens.on(button, 'onClick', function() print('clicked') end)       -- UnityEngine.UI.Button
Lens.on(slider, 'onValueChanged', function(value) print(value) end)             -- the function gets the arguments of the event
click.remove()

-- Unreal
Lens.on(button, 'OnClicked', function() print('clicked') end)                   -- UMG.Button
Lens.on(actor, 'OnActorBeginOverlap', function(me, other) print(other) end)
```

- The first argument is an object, the second the name of the event, which is the name of the field or property. It can only be used on the main thread.
- You only get the events of this one object. Objects that appear later need their own listener: hook a method that is called when a new one appears and call `Lens.on` in there; no polling is needed. `General/button-clicks.lua` shows how: it logs the clicks on every button, and learns of new ones from `Construct` of `UMG.UserWidget` in Unreal and from `OnEnable` of `UnityEngine.UI.Selectable` in Unity.
- Listeners are removed when the script stops.
- **Unity**: `UnityEvent`, C# `event`s and fields of a delegate type all work, but the handler cannot return a value. For static C# events, pass the class as the first argument. C# events with parameters (such as `Action<Scene>`) cannot be listened to in older versions of Unity and in some IL2CPP games; you get an error that says so. In that case use `Lens.hook` on the method that raises the event. `UnityEvent` does not have this limit.
- **Unreal**: every field shown as a “MulticastDelegate” works. The handler cannot change the arguments of the event.
- If the game assigns a new event object to `onClick`, listen again.

## Mouse, keys and the object pointed at

```lua
local hit = Lens.pick()                 -- what the mouse points at now; nil if nothing
local hit = Lens.pick(960, 540)         -- or at a point of the picture, in pixels from the top left

local click = Lens.onClick(function(hit)
  if hit then print(hit.object, hit.point.x, hit.distance) end
end)
Lens.onClick(print, { button = 'right', block = true })   -- the right button, and the game does not get it
Lens.onKey('F', function(hit) end)      -- when F is pressed
Lens.onKey('WheelDown', function(hit) end)  -- for each notch the wheel turns down; 'WheelUp' for up
Lens.onKey('PadA', function(hit) end)   -- button A of a gamepad
Lens.onKey(';', function(hit) end)      -- punctuation keys are written as they are
Lens.onClick(print, { mode = 'click' }) -- only in click mode, not for clicks while playing
Lens.onKey('F', print, { mode = 'game' }) -- only while playing, not in click mode or with the panel open
click.remove()
```

| Field of `hit` | Contents |
|---|---|
| `object` | The object: a `GameObject` in Unity, an `Actor` in Unreal |
| `component` | The collider or component that was hit |
| `point`, `normal` | Where it was hit and which way the surface faces, in world coordinates; in Unreal the fields are upper case `X`, `Y`, `Z` |
| `distance` | How far from the camera: usually metres in Unity, centimetres in Unreal |

- Only objects with collision can be hit (3D and 2D), not the interface of the game. Hidden actors in Unreal, such as invisible walls, are skipped; invisible colliders in Unity are hit.
- When the game has the mouse and locks it, as in first person, the centre of the picture counts.
- `onClick` and `onKey` do not fire when you click on the panel of LudoLens, type in it, or when the game is not in the foreground.
- Key names: letters, digits, `F1`–`F24`, `Space`, `Enter`, `Escape`, `Tab`, `Shift`, `Ctrl`, `Alt`, `Left`, `Up`, `Numpad0` and so on, in upper or lower case; virtual key codes work, too. Holding a key fires only once. The `button` of `onClick` is `'left'`, `'right'` or `'middle'`; in `onKey` the mouse buttons are `LButton`, `RButton`, `MButton`, `XButton1` and `XButton2` (the last two are the side buttons).
- Punctuation keys are written as their character, such as `';'`, `'['`, `'-'`, `'/'` or `` '`' ``, and are looked up in the current keyboard layout of the user. Shift does not matter, so `'~'` and `` '`' `` are the same key. If you need constants, use `VK_OEM_1` (`;` on a US keyboard), `VK_OEM_PLUS`, `VK_OEM_COMMA`, `VK_OEM_MINUS`, `VK_OEM_PERIOD`, `VK_OEM_2` (`/`), `VK_OEM_3` (`` ` ``), `VK_OEM_4` (`[`), `VK_OEM_5` (`\`), `VK_OEM_6` (`]`) and `VK_OEM_7` (`'`).
- Gamepad buttons are keys as well, see “Gamepad” below.
- The mouse wheel is `'WheelUp'` and `'WheelDown'` in `onKey`. It fires once per notch and misses none when you turn it fast; `block` and `mode` work as well. A wheel cannot be held down, so `isKeyPressed`, `createHotkey` and `ImGui.KeyButton` do not support it. To combine it with another key, check that key in the function, for example `if isKeyPressed(VK_CONTROL) then`; see `General/mouse-wheel.lua`.
- With `block` the game does not get this key until the script stops. A few games read the state of the keys directly; those cannot be blocked this way.
- With the panel open or the free cursor active, the game gets no keyboard or mouse input at all, with or without `block`; `onKey` and `onClick` still fire. To use hotkeys while playing, press `Insert` to return to the game.
- `mode` decides when it is active, for both `onKey` and `onClick`:
  - Left out: always, so in click mode, while playing and with the panel open.
  - `'click'`: only in click mode (the free cursor). Use it for scripts that place or change something on a click, or every click while playing would trigger them. The game gets no input in this mode anyway, so `block` has no effect.
  - `'game'`: only while playing. Good for gameplay keys such as a dash or a skill, which then do not fire by accident when you click things in click mode or open the panel.
- In click mode, the top of the picture lists the keys and clicks that scripts are waiting for, in groups: only in click mode, in both, and only while playing. The lists of scripts and mods show them, too. This covers `onKey`, `onClick`, `createHotkey` and `createHotkeyEx` (the last two are always active); keys that a script checks itself with `isKeyPressed` are not listed.
- Keys are checked about every 15 ms, so a shorter press can be missed. `Lens.pick` can only be used on the main thread.

### Gamepad

```lua
Lens.onKey('PadY', function(hit) end, { block = true })    -- button Y, and the game does not get it
Lens.onKey('PadRSUp', function(hit) end)                   -- right stick pushed up
createHotkey(f, VK_GAMEPAD_LEFT_SHOULDER, VK_GAMEPAD_A)    -- LB + A
local pad = Lens.gamepad()                                 -- nil if there is none
if pad then print(pad.leftX, pad.leftY, pad.rightTrigger) end
```

| Key name | Constant | Which one |
|---|---|---|
| `PadA` `PadB` `PadX` `PadY` | `VK_GAMEPAD_A` … | The four main buttons |
| `PadLB` `PadRB` | `VK_GAMEPAD_LEFT_SHOULDER` … | Shoulder buttons |
| `PadLT` `PadRT` | `VK_GAMEPAD_LEFT_TRIGGER` … | Triggers, which count from about 40 % |
| `PadUp` `PadDown` `PadLeft` `PadRight` | `VK_GAMEPAD_DPAD_UP` … | D-pad |
| `PadStart` `PadBack` | `VK_GAMEPAD_MENU` `VK_GAMEPAD_VIEW` | Menu and View buttons |
| `PadLS` `PadRS` | `VK_GAMEPAD_LEFT_THUMBSTICK_BUTTON` … | Pressing a stick |
| `PadLSUp` `PadLSDown` `PadLSLeft` `PadLSRight`, and `PadRS…` for the right stick | `VK_GAMEPAD_LEFT_THUMBSTICK_UP` … | A stick pushed to one side, by more than half |

- `leftX`, `leftY`, `rightX` and `rightY` of `Lens.gamepad()` go from -1 to 1, with right and up positive; `leftTrigger` and `rightTrigger` go from 0 to 1. They are 0 when released; the dead zone in the middle is already taken out. With several gamepads it reads the first one, while buttons count on any of them.
- XInput gamepads are supported, which means Xbox controllers and compatible ones. PlayStation, Switch and other controllers need Steam Input to be on. The Xbox button in the middle is not supported. A gamepad that was just plugged in is found within two seconds.
- `block` only works in games that read the gamepad through XInput. For sticks, only the direction you named is blocked.
- The panel and the free cursor only take keyboard and mouse; the gamepad stays with the game. With `mode = 'click'`, the game therefore also gets a gamepad button.
- `ImGui.KeyButton` can pick gamepad buttons as well. `General/gamepad.lua` shows the state of the gamepad, which is a good way to check yours.

### Showing objects in the picture and in the panel

```lua
Lens.show(hit.object)    -- opens it in the panel, frames it and finds it in the hierarchy
Lens.frame(hit.object)   -- only draws the frame, without opening the panel
Lens.frame()             -- removes the frame
```

There is only one frame at a time. When a script stops, its frame is removed.

The other way round, `Lens.selected()` gives the object that is selected in the panel, or `nil`. The user may select something else at any time, so store it in a variable if you need it for longer.

`Lens.draw` draws any lines, in both engines, and they stay visible when the panel is closed:

```lua
-- six numbers per line: from x, y, z to x, y, z
local lines = Lens.draw({ 0, 0, 0, 0, 2, 0 }, { on = hit.object, color = 0xFF9030 })
lines.set({ 0, 0, 0, 0, 3, 0 })   -- other lines instead; false if the object has been destroyed
lines.remove()                    -- removes them
```

- With `on`, the coordinates are relative to this object, and the lines move, turn and scale with it; they disappear when it is destroyed. Without it, they are world coordinates.
- `color` is `0xRRGGBB`. Nothing covers the lines; you see them through walls.
- At most 30,000 lines are drawn at once. When a script stops, its lines are removed.
- `lib/shape-lines.lua` works out the lines of boxes, spheres, capsules, convex hulls and meshes.

## Your own interface and settings

Scripts and mods can have their own buttons, sliders and key settings in the panel. Write an `onDraw`, and while the script or mod runs, it appears below it in the list. It uses [Dear ImGui](https://github.com/ocornut/imgui):

```lua
local config = Lens.config { speed = 0.3, sound = true, key = VK_F6 }
local hotkey

function onEnable()
  hotkey = createHotkeyEx(function() print('speed', config.speed) end, nil, config.key)
end

function onDraw()
  config.speed = ImGui.SliderFloat('Speed', config.speed, 0.05, 3)
  config.sound = ImGui.Checkbox('Sound', config.sound)
  local changed
  config.key, changed = ImGui.KeyButton('Key', config.key)
  if changed then hotkey.setKeys(config.key) end
  if ImGui.Button('Reset') then queue(reset) end        -- reset changes the game, so it goes to the main thread
end
```

For a complete example, see `General/game-speed.lua`; for one in a mod, see `Example Signpost`.

### Saving settings

`Lens.config` takes a table of default values and returns a table with the values the user last chose. Assigning to a field saves it, separately for each game, under `options` in `bin\config\games\<game>.json`.

- Values can be numbers, text, `true` or `false`, but not tables. Names without a default value cannot be used, and the type cannot change.
- Only values that differ from the default are saved. If an update of a mod brings a better default, users who never changed it get it, too.
- Changes are written to the file within about a second, and also when the script stops.
- Settings are stored under the `id` of the mod, or its folder name if it has none; for a script, under its path. If that name changes, the settings go back to the defaults.

### What to watch out for in `onDraw`

- It **runs at the same time as the game and cannot use the game's objects**; trying to raises an error. Store what you want to show in variables from a hook or timer, and use `queue(function)` to change the game. `sleep` and `synchronize` cannot be used either.
- It runs about 60 times per second while it is visible, and not at all when the panel is closed, another page is open or it is folded. Do not use it to measure time.
- Hooks and timers of the same script wait until it has finished drawing, and the game waits with them. An ordinary interface takes a few hundredths of a millisecond, a table with thousands of rows several milliseconds. If the average is above 2 ms, the Log says so once. Other scripts are not affected.
- If it fails, or takes more than 0.2 seconds once, this interface is switched off and the reason goes to the Log; the rest of the script keeps running. Save the script to load it again.
- `EndTable` and `TreePop` are only needed if `BeginTable` or `TreeNode` returned `true`; `PushID` and `BeginDisabled` always have to be ended.

### Controls

Controls with a value return the new value first, and then whether it was changed this time.

| Function | What it does |
|---|---|
| `Text(text)`, `TextColored(0xRRGGBB, text)` | Text |
| `Button(name)` | A button; returns `true` when clicked |
| `Checkbox(name, value)` | A checkbox |
| `SliderFloat(name, value, min, max)`, `SliderInt(…)` | A slider |
| `InputText(name, text)` | A text box |
| `Combo(name, index, {text, …})` | A drop-down list, counted from 1 |
| `KeyButton(name, key)` | Changes a key: click it, then press the new key; `Esc` keeps the old one. The value is a key code such as `VK_F6`. `Insert` belongs to the panel and cannot be chosen |
| `SameLine()`, `Separator()`, `SeparatorText(text)` | Stay on the same line, a line across, a line with a title |
| `CollapsingHeader(name)`, `TreeNode(name)` … `TreePop()` | A part that can be folded; returns `true` while it is open |
| `BeginTable(name, columns)`, `TableNextColumn()`, `EndTable()` | A table |
| `ProgressBar(0 to 1, text)`, `PlotLines(name, {number, …})` | A progress bar, a curve |
| `SetItemTooltip(text)`, `SetNextItemWidth(in font heights)` | A tooltip for the previous control, the width of the next one |
| `PushID(name)` … `PopID()` | Tells controls with the same name apart |
| `BeginDisabled(whether)` … `EndDisabled()` | Greyed out, cannot be clicked |

If two controls have the same name, add `##` and a different ending, such as `'Reset##2'`; the ending is not shown. ImGui functions that are not listed here cannot be used.

## Unreal Engine

You write scripts the same way, with these differences:

```lua
local pawn = Lens.instances(Lens.class('Pawn'))[1]        -- the module can be left out: Engine.Pawn
pawn.CustomTimeDilation = 0.5                             -- a field
local p = pawn:K2_GetActorLocation()                      -- a function; the fields of the struct are upper case X, Y, Z
p.Z = p.Z + 100
pawn:K2_SetActorLocation(p, false, true)                  -- out parameters are not passed; they follow the return value
Lens.hook(Lens.class('BP_Player_C'), 'ReceiveTick', function(call) print(call.args[1]) end)
```

- Only fields and functions that are registered in the engine's reflection can be used.
- When you assign to a **field** that is a struct, you can give only the parts to change; the others stay: `asset.Attenuation = { bSpatialize = true }`. When you pass one to a function, it still has to be complete.
- Classes cannot make objects directly as in Unity. To spawn an actor, call the engine's `BeginDeferredActorSpawnFromClass` and `FinishSpawningActor`; `General/Unreal/spawn-by-name.lua` spawns one by the name of its class, `General/Unreal/spawn-actors.lua` another one like an actor in the scene. The engine has no function to copy an actor, so you get a new actor of the same class. Objects that are not actors are made with `Lens.class('Engine.GameplayStatics').SpawnObject(class, owner)`.
- `Lens.class` only finds classes that are loaded. If a Blueprint class is not loaded, load it with the engine's own function first, then make the object:

  ```lua
  local System = Lens.class('Engine.KismetSystemLibrary')
  local class = System.LoadClassAsset_Blocking('/Game/Enemies/BP_Enemy.BP_Enemy_C')   -- nil if there is no such class
  ```

  Pass this `class` as it is to functions that need a class; `Lens.typeof` is not needed. For a complete example, see `General/Unreal/load-and-spawn.lua`. You can look up the path in the panel: Blueprint classes that are not loaded are grey in the class list; right-click and choose “Copy path”. Or use `General/Unreal/list-blueprints.lua`, which reads the engine's Asset Registry. The engine unloads classes that nobody uses, so load the class each time before you make an object; if it is already loaded, this takes almost no time.
- For parameters that are soft references (`TSoftObjectPtr`, `TSoftClassPtr`), pass the full path of the asset; paths of classes end in `_C`.
- Functions of C++ interfaces that an object implements can be called directly on the object.
- When a Blueprint calls a C++ function, a hook cannot change the arguments, only the return value. Arguments that are too complex cannot be read and are `nil`.
- Arrays, Sets and Maps that you get in a hook are only valid during that call.
- When the game changes levels, it may unload Blueprint classes and load them again later. Old hooks then no longer fire, the Log says “This hook has ended”, and you have to hook again. To learn of new objects, hook a C++ function that is never unloaded: for interfaces this is `AddToViewport` of `UMG.UserWidget`, where `call.self` is the interface about to be shown. Hook again and call `Lens.on` in there; no polling is needed.

## Assets

Browse the textures, materials, models and sounds of the game on the “Game assets” page. Right-click and choose “Copy path” to get code that you can paste into a script:

```lua
local rock = Lens.class('Engine.KismetSystemLibrary').LoadAsset_Blocking('/Game/Meshes/Rock.Rock')  -- Unreal: loads it if necessary
local rock = require('unity-assets').find('UnityEngine.Texture2D', 'Rock')                         -- Unity: only finds what is loaded, otherwise nil
```

Unity does not keep paths at run time, so assets can only be found by class and name. If several have the same name, you get one of them; use `all` instead of `find` to get all, or add conditions to tell them apart, as in `find('UnityEngine.Texture2D', 'atlas0', { width = 1024, height = 2048 })`. When a script starts by itself, the first scene may not be loaded yet, so get assets when you need them and not at the top of the script. `Lens.selected()` is the asset that you have selected. `General/list-assets.lua` shows how to look for assets by class and name in a script; `Lens.instances` only finds objects in the scene in Unity, for assets use `Resources.FindObjectsOfTypeAll`. The rest of this section is about your own files.

Your own pictures, models, sounds, AssetBundles and paks belong in `bin\assets\`, which has folders like the scripts: `General` for all games, and one for each game. Click “Assets” on the “Scripts & mods” page:

- “Import” copies the files you choose into the folder of the current game; the originals stay as they are. With an `.obj`, the `.mtl` and pictures it uses are copied as well; an `.fbx` is converted to a single `.glb` with the pictures inside; with a `.pak`, the `.utoc` and `.ucas` of the same name next to it are copied as well. You can also put files into the folder yourself; the list updates by itself.
- “Copy path” gives code that you can paste into a script, such as `Lens.assets .. '/Supraland/roof.png'`. Renaming, deleting (to the recycle bin) and showing in Explorer are in “...” or the right-click menu.

LudoLens only manages these files; it does not put them into the game. Loading, replacing, restoring, and replacing again after a level change are all up to the script. `Lens.assets` is the full path of this folder, with `/` as separator and none at the end. After changing a picture, save the script to load it again.

## Mods

A mod is a finished product: a folder with scripts and the files they put into the game. `scripts\` and `assets\` are for trying things out; once something has taken shape, put it into a mod. Every mod is a folder in `bin\mods\`:

```
bin\mods\My House\
  mod.json      description
  main.lua      runs when ticked
  lib\          modules for require, optional
  assets\       pictures, models and other files, optional
```

Click “Mods” on the “Scripts & mods” page:

- “New mod…” makes the folder, `mod.json` and `main.lua`, and opens them in the editor.
- Tick a mod to start it and untick it to stop it, which runs `onDisable()` as for any script. Ticks are remembered per game in `bin\config\games\<game>.json`, and the mod starts by itself the next time LudoLens is injected into this game. The same goes for ticked scripts in `bin\scripts\`, which are stored in the same file; the next two points apply to them as well.
- When the game is started from `LudoLens.exe`, mods are set up right at its start. In Unity games this is before the first scene, so they can hook the very first methods the game runs, but there are no objects yet. A mod that needs an object should not look for it only once in `onEnable`: wait for it with a timer, or hook the method that makes it. A mod that fails and stops at this point is tried once more after the game has got going.
- If the game ends within 10 seconds after a mod has started, no mods or scripts start by themselves in this game the next time, and the Log says so. This keeps it from crashing every time. Quitting the game yourself within these 10 seconds counts, too; just tick them again.
- Unfold a mod to see its scripts, `mod.json` and assets; click a file to open it in the editor. “Assets” switches to the list of assets and shows its `assets\`, and “Import” then puts files right there.
- “...” can move the whole folder to the recycle bin.
- To give it to others, click “Export zip…” in “...” and choose where to save it. They install it with “Install zip…”, see below. The whole folder is packed, except hidden files and names that start with `.` (such as `.git`). Unsaved changes in the editor are not included. Before you publish, fill in `id`, `version` and `author`, and raise `version` with every release, so that others can tell it is an update.

Everything in `mod.json` is optional, even the file itself:

```json
{
  "id": "my-house",
  "name": "My House",
  "version": "1.0",
  "author": "me",
  "description": "Puts a house next to the village.",
  "games": ["Supraland"],
  "main": "main.lua",
  "depends": { "building-tools": ">=1.2" }
}
```

- `id` is the name by which other mods and the settings know it. It can only have the lower case letters `a-z`, digits, `-` and `_`, and should never change after you publish. Without it, the name of the folder is used; with it, renaming the folder does not lose ticks and settings. If mods in two folders have the same `id`, neither runs; delete one of them.

- `games` are the games it is for, written like the names of script folders: the install folder or program of the game, where case and punctuation do not matter. Empty or left out means all games. Mods for other games are listed under “For other games” and cannot be started.
- Without `main` it is `main.lua`.
- `//` comments are allowed; unknown entries are ignored.

### Installing a zip

Click “Install zip…” on the “Mods” list and choose the file. You first see the name, version, author, description and games of the mod, and which dependencies are missing. It is only put into `bin\mods\` after you click “Install”; a new mod has to be ticked to start.

- **Updates**: if you already have the same mod (the same `id`, or the same folder name if there is no `id`), the button says “Replace” and both versions are shown. The whole old folder goes to the recycle bin, including files you changed; ticks, settings and the data of `Lens.data` are kept. A running mod is stopped first and started again afterwards.
- **What the zip looks like**: one mod per zip. `mod.json` or `main.lua` can be at the top level or in a folder; a zip downloaded from GitHub works, too.
- **What cannot be installed**: zips that have a password, are damaged, are larger than 2 GB, or have file names that would write outside the folder of the mod.
- Missing dependencies are not downloaded; install them yourself.
- A mod is a program and can do anything on your computer. The checks before installing only find broken zips. They do not tell you that a mod is safe, so only install mods you trust.

### Depending on other mods

`depends` says which mods this one needs, with their `id` on the left and the required version on the right:

| Written as | Meaning |
|---|---|
| `"*"` | Any version |
| `">=1.2"` | 1.2 or newer; `>`, `<` and `<=` work as well |
| `">=1.2 <2"` | All conditions, separated by spaces, have to be met |
| `"1.2"` | Exactly this version |

`ludolens` stands for LudoLens itself: if you use something that only a newer version has, write `"ludolens": ">=0.1"`. Older versions then say why and do not start the mod. The version number is at the very bottom of the “Menu” of the panel.

Versions are compared by the numbers between the dots, so 1.10 is newer than 1.9, and `1.2-beta` is older than `1.2`.

- **Order**: the mod that is needed starts first, and this one follows once its `onEnable` has finished. Stopping goes the other way round.
- **Ticks**: ticking a mod also ticks the ones it needs. If you untick one that is needed, this mod stops as well, and comes back when you tick it again.
- **Shared code**: `require` also looks in their `lib\`, so a mod can consist only of modules, with nothing but a comment in `main.lua`. Each mod has its own variables; they cannot read each other's directly.
- **Loading again**: when a needed mod changes, the mods that use it are loaded again, too.
- If one is missing, has the wrong version, is not ticked or could not run, this mod does not start, and the list and the Log say why. LudoLens does not download anything.

Scripts in a mod differ from ordinary ones in only two ways:

- `Lens.assets` is the mod's own `assets\`, so paths need no change on another computer.
- `require` looks in the folder of the mod, then its `lib\`, then the `lib\` of the mods it depends on, then `scripts\lib\`. The modules that come with LudoLens are in the last one, such as `unity-models` and `unreal-models` for placing models, and every mod can use them.

Changing any script or the `mod.json` of a mod loads the whole mod again. Files in `assets\` do not count; save a script after changing them.

`Example Signpost`, which comes with LudoLens, is a complete example: press `U` (which you can change in the panel) to put up a signpost where the mouse points, in Unity and Unreal.

## Importing pictures

PNG and JPG files are read by the engine's own functions, and the texture you get can be passed to any function that needs one.

```lua
-- Unity
local texture = Lens.class('UnityEngine.Texture2D')(2, 2)   -- takes on the size of the picture
local bytes = Lens.class('System.IO.File').ReadAllBytes(Lens.assets .. '/General/picture.png')
Lens.class('UnityEngine.ImageConversion').LoadImage(texture, bytes)   -- false if it cannot be read

-- Unreal; the first argument is any object in the scene
local texture = Lens.class('Engine.KismetRenderingLibrary').ImportFileAsTexture2D(actor, Lens.assets .. '/General/picture.png')
```

To replace the texture of an object, see `General/Unity/replace-texture.lua` and `General/Unreal/replace-texture.lua`: point at an object, press `T` to replace and `Y` to restore; everything is restored when the script stops. First set `picture` at the top of the script to your own picture.

To replace it in every level automatically, use `always` at the top of the script, with the name of the object on the left and the picture on the right. After you press `T`, the Log shows the line to paste. All objects with the same name are changed.

- Do not keep a texture in a variable for the next level: the engine clears textures that no object uses. Read it from the file each time.
- To know when a level has loaded, the Unity script hooks `SceneManager.Internal_SceneLoaded`. The Unreal script uses a timer that checks every half second whether `GameState` and `Levels` of the `World` have changed, so there it takes effect a little later. Objects that appear after the level has loaded are not changed automatically.

- What is replaced is one texture of the material; how the picture covers the object depends on the model. The script guesses by name which one is the colour. If it guesses wrong, set `property` (Unity) or `parameter` (Unreal) to one of the names listed in the Log. Objects whose colour does not come from a texture show no change, such as the houses in Townscaper.
- In Unity, the object you see and the one with the collision may be different objects. The Log then lists the names of nearby objects; put one into `target`.
- Many Unity games had `ImageConversion.LoadImage` stripped when they were built. As long as the engine still has the feature inside, LudoLens puts the method back. Such a method can only be called from scripts; it cannot be hooked and does not show in the panel.

## Importing models

To put a model into the game that was made in Blender, downloaded or generated by an AI, use the example script `General/Unity/import-model.lua` or `General/Unreal/import-model.lua`:

1. Get a GLB, FBX or OBJ file. If the model comes in several formats, prefer GLB: the pictures are inside the file and cannot get lost. Export with the default axes; it does not matter whether you choose to triangulate.
2. Click “Import” in the list of assets and choose just the model file. An FBX is converted to GLB, so write `.glb` in the script; the original FBX is not changed, and has to be imported again if you edit it.
3. Click “Copy path”, paste it into `model` at the top of the script, and run the script.
4. Point at a place and press `J` to put the model there, or `K` to take away the last one. All of them are removed when the script stops.

To have the model appear in every level automatically, use `always` at the top of the script. After you press `J`, the Log shows the line to paste. `like` is the name of an object whose material the model borrows; if the level has no such object, the model is not placed.

- **The material is borrowed**: a game only has the shaders it uses itself, so the script copies the material of the object under the mouse and puts in the colour picture of the model, or its colour if there is no picture. Normals, roughness, metalness and transparency are not read. If the model is invisible or looks strange, the borrowed material is probably unsuitable (you may have pointed at an invisible collider); set `likeName` to the name of another object.
- **Animations** in GLB and FBX files play in a loop automatically. Object animations (a windmill, a door) work in both engines. Skeletal animations (characters) work in Unity, and in Unreal 4.26, 4.27, 5.3 and 5.4, see [Characters in Unreal](#characters-in-unreal). In other versions the pose stays still, and the Log says so.
  - The first one plays by default. `animation` at the top of the script can be a name or a number, or `false` for none; each model in the `always` list can have its own. The Log lists the animations of the file when you place the model.
  - Morph animations (facial expressions) are not played. Changing the animation switches at once, without blending.
  - Every moving part and bone is calculated each frame. 40 bones take about 1–2 ms per frame, so many characters at once will slow the game down. Characters in Unreal are calculated by the engine itself and do not have this cost.
- **Collision**: `body` at the top of the script has three choices, and each model in `always` can have its own:
  - `'still'` (the default): stays in place, can be stood on and blocks things.
  - `'loose'`: falls and can be pushed, see [Models that fall](#models-that-fall).
  - `'none'`: no collision; everything passes through, and `Lens.pick` does not hit it either.
  - `weight`, `friction` and `bounce` next to it are described in [Weight, friction and bounce](#weight-friction-and-bounce).
- **Pictures of an FBX** are often separate files. They have to be in the same folder as the FBX, or in a folder next to it whose name starts with `texture`, `map` or `image`. PNG, JPG and TGA work, as do TIFF, BMP and others that Windows can read. Missing ones are listed when you import; add them and import again. Collision shapes (names that start with `UCX_`, `UBX_` and so on), coarser LODs and hidden objects are not imported.
- **GLB files that cannot be read**: those compressed with Draco or Meshopt, and those with pictures or data outside the file (which includes `.gltf`). The script says so in the Log; export again without compression and as `.glb`.
- Larger models take longer to load, and the game stands still meanwhile: about 1–2 seconds for a GLB with 300,000 points, and about 1 second for an OBJ with only 40,000.
- Unreal shows models with the `ProceduralMeshComponent` plug-in. If the game does not include it, an ordinary `StaticMesh` is used instead. No function can set normals on that, so the model is shown without lighting.

### Models that fall

`General/Unity/drop-model.lua` and `General/Unreal/drop-model.lua`: point at a place and press `P`, and the model falls from above; point at it and press `O` to push it; press `K` to remove all. In your own scripts, pass `'loose'` among the last arguments of `models.make`; `unity-models.lua` and `unreal-models.lua` show how.

- Moving objects cannot have hollows in their shape; this is a limit of the engines. Each material of the model gets its own convex hull (at most 64 points), so if the legs and the seat of a chair have the same material, the space between them is filled; with different materials it stays open. With more than 16 parts, the whole model gets a single hull.
- Characters get an upright capsule and do not fall over. Animations play as usual, but the hull keeps the shape of the resting pose.
- **Layers in Unity**: in many games, objects of certain layers pass through each other. The script asks the engine for its settings and chooses a layer that lands on the ground and touches as many moving things as possible, such as the main character. If the game has stripped the function for this (REPLACED, for example), it first tries out far away with small cubes which layers land, and the model starts to fall about half a second later. If it still falls through the ground, change `layer` in `drop-model.lua` to another number.
- **2D games** (such as Hollow Knight) have separate physics. The script then uses 2D hulls by itself, which only move and turn in the plane of the picture. The same goes for models that stay in place.
- Whether the player can push the model depends on how the game's character is written. Unity's `CharacterController` does not push anything by itself; a script has to do it.
- If the game does not include the `ProceduralMeshComponent` plug-in, the hull in Unreal is a box.

### Weight, friction and bounce

`drop-model.lua` and `import-model.lua` both have these three at the top, and each model in `always` can have its own. With `nil`, the game's own setting is used.

- `weight`: in kilograms. Only matters for models that fall. Heavy things do not fall faster, but are harder for other things to knock about. If left out, Unreal goes by volume (about 178 kg for a box of 1 metre, about 37 kg for one of half a metre), while Unity uses 1 kg whatever the size.
- `friction`: `0` is like ice, and a pushed model keeps sliding; `1` is like rubber, and it stops quickly.
- `bounce`: from `0` to `1`. `0` does not bounce, `1` returns to almost the same height.

In your own scripts, write the `body` of `models.make` as a table: `{ 'loose', weight = 20, friction = 0.8, bounce = 0.3 }`. What you leave out stays as it is.

- Friction normally depends on both things that touch. The script makes the number of the model count, whatever the ground is made of; when two models lie on each other, the engine picks one of their two numbers.
- `push` in `drop-model.lua` is the speed after the push and has nothing to do with weight, so `O` moves a heavy box just as much.
- 2D games made with older versions of Unity do not have this choice, so the script works it out from the ground you pointed at. If the model slides onto other ground, it will feel a little different.

### Collision callbacks

`General/Unity/watch-collisions.lua` and `General/Unreal/watch-collisions.lua`: point at an object and press `C`. From then on, the Log tells when something touches or leaves it; press it again to stop. This works for the game's own objects and for models that a script has placed. To do something else (add points, spawn something), change the few lines that print. To play a sound on impact, see [Playing sounds](#playing-sounds).

**Unreal**: the engine calls the following three functions on every actor. Hook them on `Engine.Actor` to get them for all actors, whether a Blueprint implements them or not:

```lua
Lens.hook(Lens.class('Engine.Actor'), 'ReceiveHit', function(call)
  print(call.self, call.args[2], call.args[7].Z)   -- itself, the other one, the impulse
end)
```

| Function | When |
|---|---|
| `ReceiveHit` | It hits something that blocks it; called again and again while they press on each other |
| `ReceiveActorBeginOverlap`, `ReceiveActorEndOverlap` | Something that can pass through enters or leaves, such as a trigger area |

- Components have to have notifications switched on: objects moved by physics need `SetNotifyRigidBodyCollision(true)` for `ReceiveHit`, and overlap events need `SetGenerateOverlapEvents(true)` on both sides. The example script only switches them on for the object you point at.
- The hook applies to all actors, which can be hundreds of calls per second in some levels, so first check in the handler whether it is an object you care about.
- Other events that are “sent by C++ and implemented by a Blueprint” can be hooked in the same way on the class that declares them, such as `ReceiveTick`. When a Blueprint calls the function of the same name in its parent class, it is not reported a second time.

**Unity**: the engine only sends messages such as `OnCollisionEnter` to C# classes that have this method, so scripts use `lib/unity-collisions.lua`:

```lua
local collisions = require('unity-collisions')
local watch = collisions.watch(object, {
  began = function(contact) print(contact.object, contact.impulse) end,
  ended = function(contact) end,
})
watch.remove()
```

- If `watch.exact` is `true`, the engine reports every contact, with its position `point`, direction `normal` and strength `impulse`. This needs Unity 2022.3 or newer, 3D physics, and a game that has not stripped the functions for it.
- Otherwise (older versions, 2D, trigger areas, and games such as REPLACED that stripped the functions) the script checks 50 times per second. There is no position or strength, and in 2D no direction either; contacts that bounce off at once can be missed.
- If you only care about one class of the game, it is simpler to hook its `OnCollisionEnter` or `OnTriggerEnter`.

### Showing collision shapes

`General/Unity/show-collisions.lua` and `General/Unreal/show-collisions.lua` draw the shapes that the engine really uses for collisions as lines:

- `V`: shows the shape of the object you point at; press again to hide it.
- `B`: shows all solid shapes within 15 metres of the camera; `N`: shows the trigger areas nearby. They have their own key because they are often so large that the camera is inside them. In games with a camera far away (such as REPLACED, about 95 metres), `B` and `N` show nothing; raise `radius` in `show-collisions.lua`, or point at an object and press `V`.

| Colour | Meaning |
|---|---|
| Blue | Stays in place, or is moved by the game itself |
| Orange | Moved by physics, falls |
| Yellow | Trigger area, can be passed through |
| Grey | The shape cannot be read, only its box is drawn |

In your own scripts:

```lua
local view = require('unity-shapes').view()   -- 'unreal-shapes' in Unreal
view.toggle(object)
view.around(15, { zone = true })              -- centimetres in Unreal; everything without the second argument, nil to end
view.remove()
```

- Terrain is not drawn. Meshes that use the triangles of the visible model for collisions, and that the game does not allow to be read, only have the grey box.
- At most 400 colliders are shown at once. Of objects that Unreal copies in large numbers, such as grass and stones, only those nearest to the camera are drawn.
- To keep the game fast, shapes are read in portions: it takes a second or two until all are there, and with many moving characters their lines lag behind a little.
- Some Unity games (such as REPLACED) stripped the function that tells whether a 2D collider is a trigger; there, 2D trigger areas have the colour of solid ones.

### Characters in Unreal

In games made with Unreal 4.26, 4.27, 5.3 and 5.4, `import-model.lua` converts a GLB with skeletal animations to the engine's own format: the model, the skeleton, and a file for each animation. You need neither the Unreal editor nor files of the game as templates. The character uses its own bones and animations, played by the engine.

- Unreal 5 games are packed in one of two ways, depending on whether there are `.utoc` files in the `Paks` folder. For now, 5.3 is only supported without them and 5.4 only with them; there was no game to test the other kind. The script says so in the Log, and the character appears but does not move.
- The result is a pak (with a `.utoc` and `.ucas` of the same name for 5.4) in the temporary folder of Windows, with a name that starts with `ludolens-`. The same model is converted only once per game. You can delete the files; they are made again the next time. To share the character, the GLB and the script are enough.
- A character needs a material that works on skeletons. If that of the object under the mouse (the ground, say) does not, the script finds another one in the game and says so in the Log. It does not just go by names: it puts a picture with four colours into the material and measures it, and only uses materials with the right colours in the right places. This takes at most 3 seconds, during which the game stands still. If the colours are wrong, set `likeName` to the name of a character in the game.
- Unreal 5.4 games usually include the materials that the engine has for GLB models (`/Interchange/gltf`), and characters use these first. Colour, normal map, metalness and roughness, cutouts (`MASK`), transparency (`BLEND`), double sides, emission and ambient occlusion then all come from the GLB. Emission has the brightness given in the file, which looks weak in levels with strong sunlight; raise `glow` in `import-model.lua`, for example to 30.
- With a material borrowed from the game, only the colour comes from the GLB; normal maps, transparency, double sides, emission and so on have no effect.
- All textures of a material have to use the same UV set. One that uses another set is not read, and the Log says so.
- Some GLB files that were converted automatically (such as downloads from Fab) have an empty UV set: every point is at (0, 0), the whole model has a single colour, and the real UVs are in another set. Such files are recognised and the other set is used, which the Log mentions; otherwise UVs are taken as the file has them.
- If the game does not have these materials and all of its characters use virtual textures, no other picture can be put in and the colours will be wrong; shape and movement are not affected. The Log warns you.
- Animations are stored with 30 frames per second; sudden jumps get a transition of one frame.
- Names of bones only keep English letters, digits, spaces, `_` and `-`; other characters become `_`.
- A point follows at most 4 bones, and a material uses at most 255 bones.
- The collision is an upright capsule that does not follow the movement, so outstretched arms are outside it. There is no transition between ragdoll and animation; that is up to the script.

To change the movement in your own scripts: `local actor, player = models.make(...)`, then `player:play('Run', { loop = false, speed = 2 })`.

### Viewing models in an empty room

Levels are full of things and mixed lighting, and a model may be hidden behind something. The following two scripts build an empty room 1 km above the level, with lights and a camera, and afterwards take it down and return to the former view. They only support Unreal for now:

- `General/Unreal/model-room.lua`: press `R` to enter or leave the room and look at the model, `N` for the next animation.
- `General/Unreal/test-characters.lua`: tests character animations automatically. It places one model after the other, compares the position of every bone with the GLB, takes screenshots, and finally writes `PASSED` or `FAILED` to the Log. Results and screenshots are in the temporary folder of Windows, with names that start with `ludolens-test-`.

The player character stays where it is and the game is not paused, so find a safe place first. During cutscenes the game keeps taking the view back; wait until you can control the character. The room is built from cubes that come with the engine; if the game does not include them, the Log says so. Your own scripts can use `scripts\lib\unreal-room.lua`; how is written at the top of the file.

### In your own scripts

The code that reads the files is in `scripts\lib\`, where your own scripts can use it: `model-files.lua` reads GLB and OBJ, `model-animation.lua` plays animations (`player:play('Run', { loop = false, speed = 2 })`, which can be changed at any time), and `json.lua` reads JSON. How to use them is written at the top of each file.

## Playing sounds

`Lens.play` plays your own sound files, in the same way in both engines. LudoLens plays the sound itself and does not go through the sound system of the game, so it also works in games that use FMOD or Wwise.

```lua
Lens.play(Lens.assets .. '/General/click.wav')                                  -- equally loud on both sides
Lens.play(Lens.assets .. '/General/roar.mp3', { on = hit.object, volume = 0.8 }) -- follows the object
local music = Lens.play(Lens.assets .. '/General/song.mp3', { loop = true })
music.set({ volume = 0.3, paused = true })   -- false if it has already ended
music.playing()                              -- true until it has ended, also while paused
music.stop()
```

| Option | Meaning |
|---|---|
| `volume` | Volume, 1 by default, at most 10 |
| `pitch` | Pitch and speed, 1 by default, from 0.05 to 4 |
| `loop` | Repeats |
| `paused` | Does not start yet; start it later with `set({ paused = false })` |
| `at` | A position in the world, such as `hit.point` |
| `on` | An object that the sound follows; give either this or `at` |
| `near` | Full volume within this distance, 2 metres by default (write 200 in Unreal) |
| `far` | Cannot be heard from this distance on, 50 metres by default (write 5000 in Unreal); 25 times `near` if that is larger |
| `ear` | The object from whose position you listen, the camera by default. Left and right always follow the camera |

`volume`, `pitch`, `paused` and `at` can be changed with `set` while it plays, the others cannot.

- **Games with a camera far away**: in side-scrollers and top-down games, the camera can be tens of metres from the character, so sounds are faint or cannot be heard, which the Log then says. Set `ear` to the player's object, or raise `near`.
- **Formats**: WAV, MP3, M4A and FLAC. OGG is not supported; convert it first. A file can be about 10 minutes long and is read into memory as a whole. Use WAV for seamless loops, as MP3 files often have a short silence at the start and end.
- Files are read in the background, so the first time takes a little longer. They stay in memory and are read again when they change. Sounds with `at` or `on` start about 0.05 seconds late.
- At most 64 sounds play at once; beyond that, the oldest is stopped. When a script stops, all of its sounds stop. When an object is destroyed, its sound plays to the end where it was, and a repeating one stops at once.
- **The game does not control it**: the game's volume settings, pausing, reverb and muffling behind walls have no effect. To stop it while the game is paused, the script has to call `set({ paused = true })`. If you need these, use `game-sounds` below.

Examples: `General/play-sound.lua` plays a sound where the mouse points with `M` and turns music on and off with `L`. With `General/Unity/hit-sounds.lua` and `General/Unreal/hit-sounds.lua`, point at an object and press `H`: it then makes a sound when it is hit, louder the harder the hit. Try it together with `drop-model.lua`.

### Using the game's own sound system

`scripts\lib\game-sounds.lua` lets the game play your files: they are muffled behind walls and follow the volume settings of the game. It is used almost like `Lens.play`, but only from Lua.

```lua
local sounds = require('game-sounds')
local options = { on = hit.object, near = 3 }
local sound, problem = sounds.play(file, options)   -- nil and the reason if this game cannot do it
sound = sound or Lens.play(file, options)           -- fall back to LudoLens itself
function onDisable() sounds.close() end             -- do not forget this; sounds do not stop by themselves
```

The options are the same, but without `ear`: the game decides from where you listen. There are two more:

| Option | Meaning |
|---|---|
| `walls` | `false` for no muffling behind walls |
| `group` | Which volume setting it belongs to, such as `'Music'`. If left out, the group for sound effects is found automatically; `sounds.groups()` lists all names |

| Game | Played by | Formats |
|---|---|---|
| Unity | `AudioSource` | WAV, MP3, OGG |
| Unity games with FMOD | FMOD | WAV, MP3, OGG, FLAC |
| Unreal | The engine's media player | WAV, MP3, M4A |

- **Preparing**: `sounds.load(file)` reads the file in advance, so that the first time is not late. After that it takes about 0.05 seconds from the call until you hear it with FMOD, 0.12 in Unity and 0.2 in Unreal. For sounds that have to come at once, such as impacts, `Lens.play` is the better choice.
- **Walls**: Unreal uses the occlusion of the engine. Unity and FMOD have none, so the library checks every 0.1 seconds whether a collider that does not move is in between, also in 2D games; characters and things that can fall do not count as walls.
- **Reverb**: sounds in Unreal go into the reverb of the level, those in Unity are affected by reverb zones. FMOD games usually have their reverb inside their own events, which cannot be used here.
- **You do not always listen from the camera**: in the main menu of REPLACED, for example, it is 280 metres from the camera. If you hear nothing, raise `near`.
- In Unreal, the sound stops at once when the `on` object is gone; elsewhere it plays to the end where it was.
- In Unreal, a sound at exactly 90 degrees to the left comes from the right; with a slight difference it is correct. The engine does the same with the game's own sounds.
- In games that use Wwise or have stripped these features, `play` returns `nil` and the reason.

Example: with `General/spatial-sound.lua`, point at a place and press `U` for a sound that keeps playing; walk around it and hide behind a wall to hear the difference.

## Particle effects

There are two libraries, used the same way in both engines and only from Lua: one borrows the effects of the game, the other makes your own particles.

### Playing the game's own effects

`scripts\lib\game-effects.lua` plays smoke, sparks and explosions that the game already has, by name:

```lua
local effects = require('game-effects')
local names = effects.find('smoke')                      -- those with smoke in the name; all of them without it
local effect, problem = effects.play(names[1], { at = hit.point, size = 2 })   -- nil and the reason if it fails
effect.stop()                                            -- no new particles, the present ones fade away
effect.remove()                                          -- gone at once
function onDisable() effects.close() end                 -- do not forget this; some effects do not stop by themselves
```

| Option | Meaning |
|---|---|
| `at` / `on` | At a position, or following an object; one of the two. When the object is gone, the effect stops |
| `size` | Size, 1 is the original |
| `turn` | Turned by how many degrees around the vertical |
| `seconds` | Stops after this many seconds. If left out, some end by themselves and others go on |

- **Unity**: only those in the current level, and those the game has already loaded; the list changes with the level. Scripts and colliders are removed from the copy, so effects that are controlled by scripts may be incomplete.
- **Unreal**: both Cascade and Niagara work, and if the game includes its list of files, effects that are not loaded are found, too. Some effects need parameters from the game to be visible, and show nothing when played on their own.

Example: `General/play-effects.lua` chooses the next effect with `X` (its name goes to the Log) and plays it where the mouse points with `G`.

### Making your own particles

With `scripts\lib\particles.lua`, the script calculates each particle, and draws it as a small picture that always faces the camera:

```lua
local particles = require('particles')
local smoke, problem = particles.start({
  at = hit.point, rate = 20, seconds = 5, life = { 1, 2 }, size = { 0.2, 1 },
  colour = { { 0.6, 0.6, 0.6, 0 }, { 0.5, 0.5, 0.5, 0.5 }, { 0.3, 0.3, 0.3, 0 } },
})
smoke.at = { x, y, z }                       -- moves the source; there are also stop, remove and playing, as above
function onDisable() particles.close() end
```

Lengths are metres in Unity and centimetres in Unreal. `life`, `speed` and `spin` can be `{ min, max }`, from which each particle gets a random value.

| Option | Meaning |
|---|---|
| `at` / `on` | Where they come from: a position or an object; `radius` is the radius of the source |
| `rate`, `burst` | How many per second; how many at once. Give at least one |
| `seconds`, `most` | Stops after this many seconds; how many at the same time, 300 by default, at most 2000 |
| `life` | How many seconds each one lasts |
| `speed`, `direction`, `spread` | Speed; direction, up by default; spread in degrees, 180 for all directions |
| `gravity`, `drag`, `spin` | Downward acceleration per second, negative to float up; drag, where 1 takes away most of the speed in a second; degrees turned per second |
| `size`, `colour` | How they change from beginning to end, with two or more values. Colours are red, green, blue and opacity, each from 0 to 1 |
| `picture` | Your own PNG; a soft dot if left out |
| `glow` | Adds up to bright light, good for fire and sparks. Only some Unity games have it; it does nothing in others |
| `closer` | How far to move them towards the camera, so that the ground does not hide them. 2D games may need more |

- **How many**: a few hundred are no problem. Measured: about 0.3 ms per frame for 300, about 1 ms for 1000.
- **No collisions**: particles pass through walls and the ground, and are not affected by lighting.
- In games with bloom (such as REPLACED), bright colours become brighter still; use darker ones.

Example: each press of `Z` in `General/own-particles.lua` makes sparks, then smoke, then fire where the mouse points.

## Saves

Back up saved games, restore them and let the game load them at once, without quitting. Normally the “Saves” page of the panel is all you need:

- **Save and back up**: makes the game save now, then makes a backup. LudoLens does not judge whether this is a good moment to save, for example during a fight or while the character is dying, so it first backs up the existing saves automatically; if the save turns out bad, restore them. **Only back up** does not make the game save and just copies the files that are there.
- **Load the last save**: goes back to what the game saved last. After changing values, save and then load, and you will know whether the change is kept.
- **Restore**: click it in the list of backups; the present saves are backed up first. `...` has renaming, opening the folder and deleting (to the recycle bin).
- **Change…**: if no saves or the wrong ones were found, give the folder yourself, and which files in it are saves.
- Results are written to the Log, starting with `[Saves]`; when the game cannot save, it is written there, too.
- The list updates by itself when the game writes a save or a script makes a backup. This uses the folder notifications of Windows, not polling.
- **Refresh**: looks again, and also loads the save script of this game again, which helps while you write one.

You can also use keys or write your own scripts. Tick `General/quick-save.lua`, and `F6` makes the game save and makes a backup, while `F7` goes back to the last backup you made yourself. You can change the keys below the script.

```lua
local saves = require('game-saves')
saves.save(function(backup, problem) print(backup and backup.id or problem) end, 'Before the boss')
saves.restore(saves.backups()[1].id, function(done, problem) print(done and 'Back again' or problem) end)
```

| Function | What it does |
|---|---|
| `save(done, name)` | Makes the game save now, and makes a backup once it is written; the former saves are backed up first |
| `backup(done, name)` | Only backs up the files that are there |
| `restore(id, done)` | Restores a backup and lets the game load it; the former saves are backed up first |
| `reload(done)` | Loads the current save again, for example after changing values and saving |
| `slots(done)` | The saves in the game and what is known about them, such as gold and playing time |
| `backups()`, `files()`, `place()` | All backups, the files that count as saves, and where the saves are |

These take a few seconds. The first five call `done(result)` when they have finished, or `done(nil, reason)` if they fail. Only one can run at a time; if the panel or another script is working on the saves, the call waits for up to 10 seconds.

- **This is not a save state**: you get back what the game itself saves. Hollow Knight always returns to the bench, Supraland to the starting point, and Expedition 33 to where you stood when you saved.
- **Data of mods is restored as well**: what is stored with [`Lens.data`](#data-that-goes-with-the-save) is part of the backup. After restoring an old backup without such data, mods start from their initial values.
- **All slots are restored together**: a backup has all save files, so the other slots go back to that time as well, and saves made after the backup are moved away. Files that did not count as saves when the backup was made are not touched.
- **Where backups are**: `bin\saves\<game>\<time>\` has the original files and a description, `backup.json`, so you can copy them back by hand without LudoLens. Only the last 10 automatic backups are kept; your own are never deleted automatically.
- **When something goes wrong**: if a backup is damaged, a file is in use or the disk is full, restoring is given up, everything is put back as it was, and you are told why.

### Teaching LudoLens how a game saves and loads

Every game saves and loads differently, and `scripts\lib\saves\<game>.lua` describes how. Those for Hollow Knight, Supraland and Expedition 33 are included and can serve as models. The file returns a table in which every entry is optional:

| Entry | Meaning |
|---|---|
| `folder`, `files` | Which folder the saves are in and which files count, such as `{ 'user*.dat', '!*_old.dat' }`; `!` leaves files out. Without `folder`, the default place of the engine is used |
| `slots(wait)` | Returns `{ { slot = 1, current = true, details = { { 'Geo', 300 } } } }` |
| `save(wait)` | Makes the game save. Just call the game's function, without checking whether it can save now; `game-saves` finds out whether the file was written and is complete |
| `leave(wait)` | Goes to a place where the game no longer writes saves, such as the main menu; leave it out if not needed |
| `load(slot, wait)` | Loads the save and returns once the character can be controlled |
| `current()` | The slot being played, `nil` in the main menu. `Lens.data` uses it; it has to return at once |
| `follow(loaded)` | Hooks the functions with which the game loads, including loading from its own menu. Call `loaded(slot, new, ready)` as soon as the game loads and before it saves the next time; `new` means a new game, and `ready()` returns true once the character can be controlled |

`wait(condition, seconds)` waits until the function `condition` returns true, and fails when the time is up, 30 seconds by default; `wait(0.5)` just waits a moment. The game keeps running meanwhile and the level may have changed, so get your objects again afterwards.

Without such a script you can still back up and restore the files of a game, but you have to load in its menu yourself, and should go to the main menu before restoring. LudoLens then looks where Steam's cloud records and the engine's default place point to. That is a guess, so it has to be confirmed before the first restore. The “Saves” page asks when you click Restore; in a script, write:

```lua
print(saves.place())                -- first look whether it is right
Lens.saves.use(saves.place())       -- if so, store it in the settings of this game
Lens.saves.use { folder = 'D:/Game/Saves', files = { '*.sav' } }   -- if not, say where; Lens.saves.use() forgets it
```

If the folder has the game's program in it, `files` is required. Progress in the registry (Unity's `PlayerPrefs`) or on a server is not included. For games with Steam Cloud, **restore while the game is running**: when it quits, Steam uploads the restored files and also deletes the ones that were moved away from the cloud. Files that are moved away while the game is closed are downloaded again by Steam. No conflict message came up in tests; if you get one, choose the local files.

`Lens.saves` has the basic functions, which only handle files: `find`, `place`, `use`, `files`, `list`, `backup`, `restore`, `rename(id, name)` and `remove(id)` (to the recycle bin). They return `nil` and the reason if they fail; `false` from `backup` means that the game is writing its files, so try again a little later.

### Data that goes with the save

`Lens.data` gives a mod or script a table that belongs to **the save being played**: it is written when the game saves, and replaced by that of the other save when the game loads one. Use it for the progress of the mod itself, such as the houses that the player has placed. For settings, use [`Lens.config`](#saving-settings), which has nothing to do with saves.

```lua
local data = Lens.data({ houses = {} }, function(data)
  -- called after each load, once the character can be controlled; also once if the script starts during the game
  for _, h in ipairs(data.houses) do build(h.x, h.y) end
end)

data.houses[#data.houses + 1] = { x = 10, y = 20 }   -- just change it, there is nothing else to do
```

- The first argument has the initial values for a new save; the function after it is optional. A script can use it only once, so put everything you want to store into this table.
- **It behaves like the progress of the game**: if you quit or load without saving, changes since the last save are gone. The same happens if you untick the mod for more than 10 seconds and tick it again; if you only changed the code and it was loaded again, it carries on.
- Values can be numbers, text, `true`, `false` and tables of these. A table is either a list that starts at 1 without gaps, or has text as keys, such as `t[tostring(id)]`. Objects of the game cannot be stored; store their name or position. If something cannot be stored, the Log says what, and nothing is written that time.
- Loading replaces the contents completely, so do not keep `data.houses` in another variable; get it from `data` each time.
- The files are `saves\<game>\mods\<slot>\<id of the mod>.json`. The saves of the game are not touched, and stopping or deleting the mod does not affect the game. Backups include them. Steam Cloud does not sync them.
- When a save is deleted in the game, its data stays; when a new game is started in the same slot, it begins with the initial values.
- The “backups” in the menu of Supraland are made by the game itself. When you load one, the data of mods is still that of the last save.

To know which save was loaded, the script for the game described above is needed; all three that are included do this. In other games, all saves share one set of data, which is written about a second after a change; when you restore a backup on the “Saves” page, it goes back as well.

If you do not want to write code, `General/save-notes.lua` can be used as it is: it keeps a note for each save.

## Importing AssetBundles (Unity only)

An AssetBundle is a package made with the Unity editor. It can hold a complete prefab, with materials, shaders, animations, particles, lights, sounds and colliders, so there is no need to borrow the game's materials as with a GLB. The price is that it is tied to the version of Unity and does not work in every game. If you only want to place a model, try GLB first.

**Building one**

1. Look up the Unity version of the game in the Log or in the properties of its exe, and install the same version of the editor, or one of the same series if you cannot get it (6000.0, for example). Tested: bundles from 6000.0.85 can be read by games with 6000.0.61 and 6000.0.63; a game with 2019.4 cannot read bundles from 6000.0.
2. Make a new project with the same render pipeline as the game (Built-in, URP or HDRP); otherwise materials are pink or invisible.
3. Put [examples/unity-editor/LudoLensBundle.cs](../examples/unity-editor/LudoLensBundle.cs) into `Assets\Editor\` of the project.
4. Select the prefabs in the Project window, right-click, choose “Build LudoLens Bundle” and save as `.bundle`. 32-bit and 64-bit games use the same file.

**Putting it into the game**: import it in the list of assets, click “Copy path”, paste it into `bundle` at the top of `General/Unity/load-bundle.lua`, and run the script. Point at a place and press `N` to put it there, or `M` to take away the last one; all are removed when the script stops. The Log lists the objects in the bundle; choose one with `object`. It also shows the line to paste into `always`, so that it appears in every level automatically.

- **If it cannot be opened**, the Log tells the version it was built with and that of the game. If the editor is newer than the game, it probably cannot be read.
- **Pink or invisible**: the game cannot show the shaders in the bundle. The script then uses the material of the object under the mouse and keeps the original colour pictures where it can. To use the game's material for everything, set `borrow` to `true`.
- 2D games are drawn in layers. What you place gets the layer of the object under the mouse, so that the foreground does not cover it.
- **C# scripts are not part of the bundle.** Components on the prefab only work if the game has a class of the same name; write gameplay in Lua.
- If the bundle uses things from another bundle, add that one to `needs`. Bundles with whole scenes are not supported.
- Some games had `AssetBundle` stripped when they were built (such as Townscaper) and cannot read bundles at all; use GLB. If only part of it is missing (as in REPLACED), the script uses the functions that are left.
- Two scripts cannot have the same bundle open at the same time.

Your own scripts can use `scripts\lib\unity-bundles.lua`, which can also get textures, sounds and so on: `bundle:load('Roar', 'UnityEngine.AudioClip')`. How is written at the top of the file; remember to call `bundles.close()` in `onDisable`.

## Importing paks (Unreal only)

A pak is a package made with the Unreal editor. It can hold materials, skeletons, animations, particles, sounds and Blueprints. If you only want a character that moves, try [GLB](#characters-in-unreal) first, which needs no editor; you only need a pak for your own materials, particles or Blueprints. The price is that it is tied to the version of the engine and does not work in every game.

**Building one** (these steps follow the rules of Unreal, but have not yet been tried with the editor)

1. Look up the engine version of the game in the panel and install the same version of the editor, such as 4.27 for a game with 4.27.
2. Make a new project. **It must have the same name as that of the game**, which is the name of the folder that contains `Content` in the folder of the game: `Supraland` for Supraland, `FSD` for Deep Rock Galactic. If it is wrong, the Log shows both names.
3. Put your assets into a folder of their own, such as `Content\MyMod\`, so that they do not have the same names as files of the game.
4. Under Packaging in the project settings, turn on Use Pak File and Generate Chunks, and turn off Share Material Shader Code (otherwise the shaders of the materials are not in the package). Turn on Use Io Store if there are `.utoc` files in the `Paks` folder of the game, and turn it off if not. Do not set up encryption or signing.
5. Make a Primary Asset Label in `MyMod`, enter a large number as Chunk ID (such as 1001), tick Label Assets in My Directory, and choose Always Cook as Cook Rule.
6. Package for Windows and take the files with `pakchunk1001` in the name from `Paks`. Do not use `pakchunk0`: it also has the project settings and files of the engine, which would replace those of the game.

**Putting it into the game**: import it in the list of assets, click “Copy path”, paste it into `pak` at the top of `General/Unreal/load-pak.lua`, and run the script. Point at a place and press `N` to put it there, or `M` to take away the last one; all are removed when the script stops. The Log lists the assets in the package; choose one with `asset`, and the animation of a character with `animation`. It also shows the line to paste into `always`, so that it appears in every level automatically.

- Static meshes, skeletal meshes and Blueprints of actors can be placed in a level. Get other assets with `paks.load('/Game/MyMod/Roar')` and use them yourself.
- **It was opened, but the asset is said not to exist**: the editor probably has a different version than the game, or the path is wrong.
- **The engine refuses to open it**: games with `.utoc` files (such as Expedition 33) need the `.utoc` and `.ucas` of the same name, all three files together. The assets of such packages cannot be listed, so you have to write the path yourself.
- An opened package stays open until the game is closed, and its files cannot be replaced or deleted meanwhile. Restart the game to use a new one.
- Only 64-bit games are supported. Games that are signed refuse packages without a signature.

Your own scripts can use `scripts\lib\unreal-paks.lua`; how is written at the top of the file. It calls the engine's `FCoreDelegates::MountPak`, which is `Lens.class('Core.CoreDelegates').MountPak(full path, priority)` in a script and returns `true` if it worked. The engine does not register this function; LudoLens finds it, so it cannot be hooked.

## Let your AI write it (MCP)

Your own AI can connect to the running game: it can look up classes and objects, try Lua in the console, write and run mods, read the errors and fix them.

### Chatting in the game

1. Install Claude Code or Codex. They use your own subscription; no API key is needed. If you already use their VS Code extensions or the Codex app, there is nothing to install.
2. After injecting, click “AI” at the top right of the panel and tick “Let AI programs on this computer use LudoLens”. It is off by default, and your choice is remembered (`bin\config\settings.json`).
3. Type what you want, such as “When I land, a ring of dust should rise around my feet”. `Enter` sends it, `Shift+Enter` starts a new line. If you are not signed in, the chat has a “Sign in” button: it opens the sign-in of that program, and LudoLens does not see your account. Every step the AI takes is listed; hover over one to see all of the code, right-click to copy it.

- If an object is selected in the panel, it goes along with your message, so you can say “make this twice as large”. Untick it to leave it out.
- The AI can take screenshots to see the result, but it cannot hear sounds or tell how something feels. If something is off, just say so, such as “the sound is too quiet”.
- “Stop” interrupts it; mods it has written and changes it has made stay. “New chat” makes it forget what was said; the former chat stays in the history.
- Click the thumbtack next to “AI” to turn the chat into a small window that lets you follow the progress while you play.
- **History**: chats are saved automatically, separately for each game. Click “History” to search the titles, open one and continue it, or delete it (to the recycle bin). The AI reads what was said before, but not what its tools returned; the game may have changed, and it looks things up again when it needs to. Chats are JSON files in `bin\chats\<game>\` and are not encrypted.
- The AI ends when you unload LudoLens or quit the game. Its mods stay.
- **Choosing the program, the model and the effort** is done below the input box and remembered.
  - By default the program's own settings apply. What you choose here only applies here and does not change the settings of the program. The lists of models and effort levels come from the program itself; some models have no effort levels.
  - Higher effort is slower and uses up more of your allowance.
  - You can change it in the middle of a chat, even to the other program, which then reads what was said before.
- **Subscription and API key**: if Claude Code is signed in with a subscription and there is also an `ANTHROPIC_API_KEY` in the environment, the subscription is used; to use the key, tick it in the drop-down list of the program. If `ANTHROPIC_BASE_URL` is set (another service), the key is used as usual. Codex uses whatever you signed in with. When you pay by usage, “API” is shown after the name of the program.
- Claude Code only has the tools of LudoLens. For Codex, running commands, web access and your other MCP servers are turned off; what is left of its own features runs in a read-only sandbox and cannot change files. The mods it writes through LudoLens are not affected by this.
- **If it says “Not installed”**: LudoLens looks for the official installers, npm, WinGet, PATH, and the extensions of VS Code, Cursor and Windsurf. A copy that is only in WSL cannot be used; install one in Windows. The Claude desktop app does not count; install Claude Code.
- If there are several copies of Codex on the computer, the newest is used. An old one may not support current models; you are then told to choose another model or to update.

### Connecting from an AI program outside the game

Claude Code, Codex and other programs that support MCP can connect as well: click “Connection…” in the AI chat and copy the command or settings for your program. You only need to do this once; when the game restarts, the AI does not have to connect again.

### Changing what the AI is told

The instructions are two Markdown files in the folder `ai` next to `LudoLens.exe`. You can change them with any text editor, without building LudoLens:

| File | Content | Who reads it | When a change counts |
|---|---|---|---|
| `ai\modding.md` | How to write scripts and mods | Every AI, in the game and outside | When the AI connects again |
| `ai\chat.md` | How to answer in the chat | Only the chat in the game | With “New chat” |

A new version of LudoLens brings its own files, so keep a copy of what you have changed. If a file is missing or empty, you are told: the chat does not start, and an AI outside the game is asked to tell you. The descriptions of the single tools are part of the program, as they have to fit it.

### Permissions and tools

Once this is on, the AI can run any Lua in the game. **This code can do anything the game's program can do, including reading and writing your files**, so only connect an AI you trust. If you want to confirm each time before it runs code, set that up in the AI program. Changes may end up in your saves; back up important ones first. The connection is only open to the same user on this computer and does not go over the network, but the AI program sends what it reads (class names, logs, scripts, screenshots of the game) to its provider.

The tools for the AI:

| Tool | Purpose |
|---|---|
| `status` | Which game and engine, what is selected in the panel, which mods there are |
| `search`, `describe_class` | Find classes, methods and fields by name; see the members of a class |
| `find_objects`, `hierarchy`, `inspect` | Find objects, see the scene hierarchy, see the current values of an object |
| `find_assets` | Search the game's own textures, materials, models, sounds and so on by name and kind; the results include Lua that can be used in a script. In Unreal it can be limited to a folder and includes assets that are not loaded; in Unity only loaded ones |
| `view_asset` | See the picture of a texture, sprite or material, for example to tell textures with the same name apart |
| `run_lua` | Run Lua in the console, sharing its variables with what you type there. At most 10 seconds by default; after that the console is reset |
| `screenshot` | Take a picture of the game window, even when it is behind others, but not when it is minimised. It can start, run some Lua, and then take up to 6 pictures at given milliseconds, to catch effects that are over quickly; it can wait for a text in the Log before the time starts; and it can take only a part, enlarged. The panel and its frames are not included, nor are other windows |
| `read_log` | Read the Log |
| `list_files`, `search_files`, `read_file` | See mods, included scripts, the list of assets and this document |
| `create_mod`, `write_file`, `edit_file`, `set_running` | Make a mod, write files of mods and scripts, switch them on and off; waits until they run and tells the AI about errors |

The tools that write files can only write `.lua`, `.json`, `.txt` and `.md` in `bin\mods\` and `bin\scripts\`, and cannot delete files (`run_lua` does not have these limits). You can see the code it runs and the results of its changes in the panel. If several games are connected at once, the AI has to say which one it means. If the game runs as administrator, the AI program has to as well.

## Threads and time

Scripts run on the main thread of Unity, and so do timers. The only exception are hooks: they run on the thread that calls the method. Using Unity objects on another thread raises an error; use `Lens.main(function)` to get to the main thread.

To do something every frame, hook an `Update` of the game. For timers, see the next section.

## Functions as in Cheat Engine

The language is Lua 5.3, as in Cheat Engine. The following functions have the same names and usage as there. They work on the current game, so no process has to be opened first:

| Purpose | Functions |
|---|---|
| Reading memory | `readByte` `readSmallInteger` `readInteger` `readQword` `readPointer` `readFloat` `readDouble` `readString` `readBytes` |
| Writing memory | The matching `write…` |
| Addresses | `getAddress` `getAddressSafe` `registerSymbol` `unregisterSymbol` `enumModules` `getModuleSize` |
| Byte patterns | `AOBScan` `AOBScanUnique` `AOBScanModuleUnique` |
| Timers | `createTimer(milliseconds, function)`; `createTimer()` returns a timer with `Interval`, `OnTimer`, `Enabled` and `destroy()` |
| Keys | `isKeyPressed` `createHotkey` `createHotkeyEx`, and constants such as `VK_F1` |
| Threads | `queue` `synchronize` `inMainThread` `sleep` |
| Other | `print` `showMessage` `getTickCount` `targetIs64Bit` |

An address can be a number or text: `'GameAssembly.dll+1A2B'`, `'[[game.dll+10]+20]+8'`, `'kernel32.Sleep'`. Reading returns `nil` and writing returns `false` if it is not possible; the game does not crash.

What is different from Cheat Engine:

- `showMessage` only writes to the Log and opens no window, which would halt the game.
- `sleep` stops the thread it is on, which on the main thread means that the game stands still. Use `createTimer` to wait.
- The game stands still during `AOBScan`. `AOBScanModuleUnique` only searches one module and is much faster.
- There are no forms, memory records, auto assembler, debugger or `mono_…` functions, so scripts from CT tables usually do not run as they are. Use `Lens` to find classes and methods.

`require('name')` loads `name.lua` from the folder of the script, `scripts\` or `scripts\lib\`; files in `lib` do not appear in the list of scripts. Changing a module does not load anything again; save the script that uses it. To protect the game, `os.exit` and loading DLLs have been removed. File names for `io.open` are UTF-8 and can have any characters.

## Not supported at present

- Generic methods for which no code was compiled
- Calling methods on structs: in scripts, a struct is only data
