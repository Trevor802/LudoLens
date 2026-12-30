# User guide

English | [简体中文](guide.zh-CN.md)

For an introduction, see the [README](../README.md). `bin\` stands for the folder that LudoLens is in.

## Starting and injecting

Double-click `LudoLens.exe`. It lists the Unity and Unreal Engine games installed on your computer (from Steam, Epic and GOG). Keep the files of the folder together; 32-bit and 64-bit games are recognised automatically.

- **Games that are not running**: click “Start with LudoLens” (or double-click). LudoLens lets the store start the game and injects as soon as its process appears, so launch options set in Steam and cloud saves work as usual. The game pauses briefly at the start until the mods you have ticked are set up: Unity games before they load the first scene, Unreal games when their window first responds (the map of the menu may already be loaded by then)
- **Games that are already running**: these are at the top. Click “Inject” (or double-click), and LudoLens switches to the game
- **Games that are not listed**: click “Add game…” and choose the program; right-click to remove it. A game also appears in the list once you have started it yourself

Games with EasyAntiCheat or BattlEye show “Anti-cheat” as their status. Selecting one explains the risk, and a double-click asks for confirmation first. The command line injector only prints a warning. If the game runs as administrator, the launcher offers to restart itself as administrator.

“Unload” in the “Menu” at the top right removes LudoLens from the game. Until then the DLL is in use and cannot be built again. “Quit the game...” in the same menu closes the game after you confirm, like the close button of its window; if it is still open after 8 seconds, you can force it to end.

The interface is in English by default. Choose another language from the drop-down list at the top of the launcher or in the “Menu” of the panel; both share this choice. There are English, 简体中文, 繁體中文, 日本語, 한국어, Deutsch, Français, Español, Português (Brasil) and Русский.

English and Simplified Chinese are part of the code. Every other language is a file `bin\languages\<code>.json` with the English texts as keys. To add a language, copy a file, change its file name and `name`, and translate it; it is in the menu the next time you open LudoLens. Texts without a translation appear in English. Placeholders such as `%s` and `%d` must be of the same kinds and in the same order as in English, otherwise that text appears in English, too.

## Please note

- **Only for your own single-player games.** Do not use it in online games or games with leaderboards.
- **Games with anti-cheat are at your own risk.** First turn off the anti-cheat in the way the game itself supports, and only play offline. While anti-cheat is running, injecting will probably fail and may get your account banned, even in single-player mode, and sometimes only after a while. LudoLens recognises EasyAntiCheat and BattlEye and warns you, but does not stop you. It does not recognise others, so look out for them yourself. LudoLens does not get around anti-cheat or hide from it.
- **Back up your saves first.** Changing variables and running scripts and mods can damage saves or crash the game.
- **Check the terms of the game.** Some games do not allow modifications. You bear the consequences yourself; LudoLens is provided as it is, without any warranty (see [LICENSE](../LICENSE)).
- **Mods and scripts are programs** and can do anything that the game's program can do, including reading and writing your files. Only install those you trust.
- **Antivirus programs may raise an alarm.** LudoLens injects its own DLL into games, and it is not digitally signed yet. Only download it from the project's own release page, and check the SHA-256.
- **Privacy**: LudoLens itself does not go online and collects no data. If you turn on the AI chat or MCP, the AI program sends what it reads (class names, logs, scripts, screenshots of the game) to its provider. Logs may contain names of your folders and your user name, so look through them before you attach them to a report.

## Features

- Browse and search classes by assembly. Switch to “Methods” to search method names across all classes; tick a result to monitor it, or click it to go to its class. Switch to “Fields” to search field names across all classes (such as `health`; constants are not included); click one to list the objects that have this field. Opening an object scrolls to the field and marks it, and for a static field you see its value right away. Results can be shown as a tree by namespace and class, or as a list
- Look up names for scripts: right-click a class in the class list to copy its name, or to copy it as `Lens.class('…')`. Right-click a field, property or method to copy its name; for methods you can also copy a call with the names of the parameters. When no instance is selected, the “Fields” tab lists the fields that objects of this class have, inherited ones included; tick “Inherited” in the “Methods” tab to list the methods of the base classes as well
- Blueprint classes in Unreal games that are not loaded are listed as well, in grey, and are searched along with the others. Right-click to copy the full path and paste it into a script that loads the class (see `General/Unreal/load-and-spawn.lua`). The panel does not load them by itself, so you cannot see their fields and methods before that. They turn to the normal colour within a few seconds of being loaded, and back to grey when unloaded. The list comes from the engine's Asset Registry. It is incomplete if the game was packaged without it or with only part of it, and very old engines may not have one. It also has a few entries that cannot be loaded as classes, such as macro libraries
- Keep classes you use often as favorites: click the star next to the name of the class, or right-click it in the class list. Favorites are at the top of the left column; click to open, right-click to remove. Classes that come with Unity are shared by all games, others only appear in the game where you added them
- Three columns: classes, the instances of a class, and the contents of the selected instance. Instances can be filtered by name and gone through with the up and down arrows. For classes without instances, the middle column is folded away
- Scene hierarchy: switch the left column to “Hierarchy” to browse the objects of all loaded scenes as parents and children (inactive ones included, in grey). You can search by name, go through them with the up and down arrows, and fold and unfold with left and right. When you look at any object or component, “Show in hierarchy” takes you to its place
- Frame: tick “Frame” in the panel (off by default) to outline the object you are looking at in the picture of the game in green, with solid lines where it is visible and dashed lines where something covers it. The size comes from the visible shape of the object and its children, or from the colliders if there is none; without either, only the position is marked. The frame turns with the object, except for objects that do not provide the data for it (such as static objects merged when the game was built, and particles), which the panel then says. Interface elements are framed by their rectangle
- See the fields and properties of an object and follow references from one to the next; for a GameObject, the components are listed as well. Most data of the engine's own classes has to be read from properties. Common ones that are known to be harmless are updated automatically; for the others click “Read”, because reading runs code of the game
- Change fields and properties that are numbers, booleans, enums, text or structs (Enter writes the value). Changing `activeSelf` of a GameObject is the same as calling `SetActive`
- Fill in parameters, run a method and see what it returns. For parameters of a reference type, click to choose an object. `ref`/`out` are supported, and their results are listed as well
- Change elements of arrays; long arrays have 200 per page, and you can go straight to an index. Right-click a field, property or element of a reference type to set another object or `null`
- Monitor methods: tick them in the “Methods” tab, and the arguments, return value, caller, duration and nesting of every call go to the Log, without pausing the game
- Log panel: calls of methods and the game's own `Debug.Log` (with warnings, errors and exceptions) are listed together in order of time. You can filter, pause and copy, and fold equal entries into one line with a count. Ticks in the list of instances decide whose calls are shown (all by default; with a filter, “All” and “None” only apply to the instances listed). The list follows the newest line; scroll up to stop that, and return to the bottom or click “Latest” to resume. Click a line for details, and an object in it to see its fields
- Conditions: give a monitored method a condition, and only calls that meet it are recorded, such as `damage > 10 && this.hp < 50`. Conditions can use the parameters, `this`, `return` and their fields; how to write them is described below
- Monitoring is remembered: the methods and conditions are saved per game and restored the next time you inject. When the game is started from LudoLens, this happens before the first scene (in Unreal games when the window first responds), so calls at the very beginning are recorded, too. If a class is not loaded yet, monitoring starts once it is; if a method no longer exists, you are told why and can click “Forget” in the “Monitoring” list. If the game ends within 10 seconds of restoring, nothing is restored automatically the next time; click “Restore now” in the list
- Call stack: open a recorded call to see the whole chain of methods, from the direct caller up to the engine; it can be copied
- Picking objects: tick the script `General/pick-object.lua`, move the mouse over an object in the game and press `F8`. The object is opened, framed and shown in the hierarchy; while the game has the mouse, the object in the centre of the picture is picked. `frame-object.lua` only draws the frame, `show-collisions.lua` draws the collision shapes, and `hide-object.lua` hides objects. The keys are at the top of the scripts, and you can change them. Only objects with collision can be picked (3D and 2D), not the interface of the game. In your own scripts, use `Lens.pick`, `Lens.onClick`, `Lens.onKey`, `Lens.show`, `Lens.frame` and `Lens.draw`
- Watching variables: tick a field, static field, array element or common property to add it to “Variables” at the bottom of the panel. There you see the current value, a curve (numbers, booleans, enums, vectors and colours), and the time, old value and new value of every change. Click the thumbtack to take it out into a small window and watch while you play
- Scripts that come with LudoLens: the “Scripts & mods” page shows `bin\scripts\` by folder: `General` for all games, and one for each game, with that of the current game first. Ticks are remembered per game, and the scripts start by themselves the next time, before the first scene if the game is started from LudoLens. The scripts can be used as they are or read as a tutorial; start with `General/first-script.lua`
- Mods: a mod is a folder in `bin\mods\` with scripts and the pictures and models they use. You can make, switch and delete them; ticked ones start by themselves the next time. Zip the whole folder to share it. For the format, see [docs/scripting.md](scripting.md#mods)
- Game assets: browse the game's own textures, materials, models, prefabs, sounds, animations, texts and so on by kind, and search them. Textures, sprites and materials have thumbnails and a large picture. Select one to see its size, format and other details, or go to the “Inspect” page for all of its fields. Right-click and choose “Copy path” for code to paste into a script. In Unity, only what the game has loaded is listed. In Unreal, the folders are shown as a tree; click one to see only what is in it. What is in the files of the game but not loaded is listed, too, and only loaded when you click “Load”. Some games have stripped the functions needed to read pictures; there you get the list without previews
- Assets: manage your own pictures, models, sounds, AssetBundles for Unity and paks for Unreal in `bin\assets\` (models can be GLB, FBX or OBJ; FBX is converted to GLB, and OBJ is imported with its materials and pictures). There are thumbnails, searching, importing, renaming and deleting, and paths can be copied for scripts. What becomes of them in the game is up to a script, see [docs/scripting.md](scripting.md)
- Sounds: scripts can play your own WAV, MP3 and other files, with volume and left and right according to the distance and direction from the camera, and following an object. This does not use the sound system of the game and works in both engines. There is also a library that lets the game itself play them, muffled behind walls and under its volume settings, see [docs/scripting.md](scripting.md#playing-sounds)
- Particle effects: scripts can play the game's own effects (smoke, sparks, explosions) by name, or make particles with your own pictures, colours and movement, in the same way in both engines, see [docs/scripting.md](scripting.md#particle-effects)
- Saves: the “Saves” page lists the saves of the game with details such as gold and playing time. You can back them up, restore them and let the game load at once, without quitting, and you can save where the game does not let you. Hollow Knight, Supraland and Expedition 33 are supported; for other games you can write a small script, see [docs/scripting.md](scripting.md#saves)
- Scripts: use Lua to read and write fields, call and hook methods, and change arguments and return values. Saving the file loads it again, and output goes to the Log. The panel has a code editor. Like the console, it has completion and parameter hints (including the classes, fields and methods of the current game), and also syntax colours, automatic indentation, searching, and marks on lines with errors. Lua also has a console, and functions as in Cheat Engine for memory, byte patterns, timers and hotkeys. See [docs/scripting.md](scripting.md)
- Chat with your own AI inside the game (needs Claude Code or Codex), or connect from an AI program that supports MCP. It can look up classes and objects, try Lua and write mods, and correct them by the errors and screenshots of the game, see [docs/scripting.md](scripting.md#let-your-ai-write-it-mcp)
- Everything is in one window: the four pages “Inspect”, “Game assets”, “Saves” and “Scripts & mods” at the top, the AI on the right, and Log, Console and Variables at the bottom. The right and the bottom can be folded away, and the borders can be dragged
- Thumbtacks: the list of scripts, the editor, the AI, the Log, the Console and Variables can each be taken out into a small window with their thumbtack, which stays in view while you play; click it again to put it back. The whole main window can be pinned, too. The layout is remembered per game, and the default can be restored in the “Menu”
- The “Menu” can change the volume of the game or mute it. This is the same volume as that of the game in the Windows volume mixer, and both always agree
- “Pause the game while the panel is open” in the “Menu” is off by default and remembered per game. The game goes on with the free cursor or when you return to it, stays paused when you switch to another program, and goes on for a moment while saving or loading. In Unity this uses `Time.timeScale`; while paused, the game and scripts read and write the speed as it would be without the pause. In Unreal it uses `SetGamePaused`. Pictures and sounds that do not depend on the game's time may go on
- The panel is shown right in the picture of the game. It can be moved and resized, and the “Menu” has its transparency. `Insert` switches between three states in turn: **panel** (keyboard and mouse are yours; the game gets no keys, clicks or mouse movement) → **free cursor**, also called click mode (without the panel; there is a border around the picture, and at the top you see the object selected in the panel and the keys and clicks that running scripts are waiting for, grouped into only in click mode, in both states, and only during play. The game gets no keyboard or mouse input here either, so you can safely point at and click things in the picture; only scripts receive it) → **game** (mouse and keyboard belong to the game). Pinned windows are also shown during play, but only to look at: they cannot be clicked and have no buttons or input boxes. With the free cursor, all windows are hidden

Tested in Townscaper (32-bit, Unity 2020.3) and REPLACED (64-bit, Unity 6000.0), which both use IL2CPP, and for Mono in Inscryption (32-bit, Unity 2019.4) and Hollow Knight (64-bit, Unity 6000.0).

### Unreal Engine

**What works**: browsing and searching classes, instances, fields (with structs, arrays, Sets and Maps), components of actors and lists of functions; changing fields; running and monitoring functions; watching variables; all of this from scripts, including hooks; the scene hierarchy; frames around objects; and text and runtime errors from Blueprints in the Log.

- **Log**: shipping games are usually built without the logs of the engine and of C++ code (`UE_LOG`), so these cannot be seen. What can be seen are `Print String`, `Print Text` and `Print Warning` of Blueprints (unless they were removed in packaging; text that is put together sometimes shows as `…`), Blueprint errors such as reading an empty reference (`Accessed None`, with the object, the variable and the Blueprint call stack), and warnings of the engine about calls from Blueprints.
- **Hierarchy**: lists the actors of each level and the actors attached to them, with the main level first. Hidden ones (`bHidden`) are grey. Levels that are loaded but not visible yet are listed as well. Components are not in the hierarchy; select the actor to see them on the right.
- **Frame**: drawn by the panel, and stays when the panel is closed. It lags one or two frames behind when the view turns. It surrounds the selected actor or component itself, without actors attached to it. Dashed lines rely on the collision test of the game, so lines behind something without collision are still solid. For characters, particles and deformed meshes, only a box along the axes of the world is known, and the frame does not turn with them. UMG interface elements have no frame.
- **Changing values**: numbers, booleans, enums, text, object references, and structs made of numbers can be changed. Elements of Sets, keys of Maps and soft references cannot, and arrays cannot grow or shrink. Changing a field directly does not notify the engine: changing `RelativeLocation`, for example, may not move anything in the picture; run `K2_SetActorLocation` to move an object.
- **Running functions**: only functions registered in the engine's reflection can be run. A few actors are in a level that is not active; the engine skips their functions without a message and returns nothing or 0, while reading fields still works. For array parameters, the panel only accepts `()`, an empty one; scripts can pass an array that exists in the game. For soft references, pass the path of the asset in a script.
- **Classes**: the class list only has loaded classes as full entries. For Blueprint classes that are not loaded, look up the path with the script `list-blueprints.lua`, then load and spawn them with `load-and-spawn.lua`. Blueprint classes come and go with the levels, and the list is updated within a few seconds. Class names are written as `Engine.Actor`, and those of Blueprints as `Game/Blueprints/Player.BP_MyCharacter_C`; in scripts, just `Actor` is enough.
- **Monitoring**: shows the arguments, return values and out parameters of Blueprint and C++ functions, and the call stack of Blueprints (a C++ caller only appears as the game's C++ code). Direct calls between C++ code do not go through reflection and cannot be seen. For an event that is empty in the base class, monitor the function of the same name in the Blueprint class that implements it. When a Blueprint calls a C++ function, arguments that are complex expressions show as `…`; scripts cannot change the arguments of such calls either, only the return value. When a monitored function is unloaded, the Log says so, and monitoring resumes once the class is loaded again (with its condition; hooks of scripts do not come back by themselves). Calls in the first one or two seconds after loading can be missed, such as `ReceiveBeginPlay`.
- **Text**: a few formatted Texts are not recognised and show as `…`. A Text from a string table that is not loaded shows as `<table key>`; in UE 5, Texts from string tables show the original and not the translation.
- **Full screen**: many Unreal games use exclusive full screen by default. After injecting, they are switched to a window that fills the screen so that the panel can be shown, and switched back after unloading.

**Tested in** Refunct (32-bit, UE 4.14), Supraland (UE 4.26), Deep Rock Galactic (the game does not state its version; the panel shows 4.25+), Chained Together (UE 5.3) and Clair Obscur: Expedition 33 (UE 5.4 or later). Of these, Supraland was tested in a level (about 16,000 actors), Deep Rock Galactic in the space rig and two solo missions, Chained Together in a single-player level (about 46,000 actors), and Clair Obscur in Lumière at the beginning (about 23,000 actors). 4.15–4.25 and 5.0–5.2 have not been tested, and this is the only game tested with 5.4 or later. If the structures match, LudoLens works; if not, it says what is missing.

### Known limits

- When you choose an object, only Unity objects in the scene and the last 30 objects opened in the panel are listed. To choose another, open it once first.
- Properties that the game does not use may have been stripped when it was built and are not listed.
- Objects that do not derive from `UnityEngine.Object` cannot be listed directly; follow a reference to get to them.
- Games in exclusive full screen can only be switched to a window for the panel if they use Direct3D 11 or 12 (only tested in Unreal games with D3D11). With Direct3D 9, OpenGL or Vulkan, set the game to windowed or borderless yourself. (“Full screen” in Unity games is borderless by default, so usually there is nothing to change.)

### Writing conditions

Select a monitored method in the “Methods” tab, or click “Monitoring” above the Log, and type into the input box. Press Enter or click elsewhere to apply it; empty the box to remove it. If there is a mistake, the reason is shown in red and the former condition stays.

| Written as | Meaning |
|---|---|
| `damage > 10`, `at.y <= 0` | Parameters and their fields; `==` `!=` `<` `<=` `>` `>=` can be used |
| `this.stats.hp < 50` | Fields of the object of the call, as deep as you like; automatic properties work, too |
| `return == false` | The return value |
| `name ~ "boss"` | The text contains this, in upper or lower case |
| `mood == "Angry"` | The name of an enum member |
| `target != null`, `target == this` | Whether an object is empty, or the same one |
| `isCrit && !(damage < 5 \|\| blocked)` | Combinations |

Values are compared as they are when the call begins (except `return`). Properties that run code, elements of collections and arithmetic cannot be used.

Limits of watching variables:

- Values are read at most once per frame, so a change that is undone within a frame is not seen, and reading may be less frequent while the panel is hidden.
- When an object is destroyed (on a scene change, for example), its record is kept. As soon as an object with the same class, name and place appears, it takes over automatically, with the time marked in yellow in the list of changes. An object at another place also takes over if it is the only one with that name. If there are several, LudoLens does not guess; tick the right one yourself.
- Curves cover the last 2 minutes, and at most 1000 changes are kept per variable.
- Properties that have to be read with “Read” cannot be watched.

Limits of monitoring:

- At most 100 calls per second are recorded for each method (for all ticked instances together; the others are counted separately and do not take up room), while the count includes all calls. With a condition, only calls that meet it take up room. The Log panel keeps the last 5000 entries by default, which can be changed in “Options” above the Log (up to 100,000, or 20,000 in 32-bit games); this limit does not apply to the log file
- Calls that were inlined by the compiler cannot be seen
- The compiler merges methods with the same contents, so monitoring one of them also shows the others (the “Monitoring” list tells you)
- In 64-bit games, methods that are too short cannot be monitored; empty methods have nothing to monitor, and you are told so
- Inlined methods are missing in the call stack. Generic methods in IL2CPP only show an address. 32-bit IL2CPP games lack complete information about the stack, so some levels may be missing or it may end early
- In Mono games, generic methods, methods of delegates, and static methods and structs with type parameters cannot be monitored. Mono compiles a method as soon as you start monitoring it, so the static constructor of its class may run early

## Settings

Settings are JSON files in `bin\config\`:

- `settings.json`: shared by all games, with the language (`language`), the AI (`ai`), games you added (`games`), the Log (`log`) and favorite classes of the engine (`favorites`)
- `games\<game>.json`: for each game, with the mods (`mods`) and scripts (`scripts`) that are ticked, monitored methods and conditions (`watches`), favorite classes (`favorites`) and a place for saves that you chose (`saves`)

You can edit them by hand, preferably while the game is closed; changes apply the next time you inject. `//` comments are allowed but are lost the next time the file is saved. Delete a file to return to the defaults. If a file has a mistake, LudoLens treats it as empty and keeps the original as `.broken` before saving; for the settings of a game, the Log also tells the line. `trial` means that something has just started by itself and may still crash the game; it is removed after 10 seconds.

## Log files

The Log is also written to `bin\logs\<game>.log`, in the same way as the logs of Unreal Engine:

```
Log file open, 12/27/26 01:48:22
[2026.12.27-01.48.28:240]LogGame: Error: an error of the game
[2026.12.27-01.48.28:242]LogScript: [first-script.lua] hello
```

- `LogGame` is the game's own log, `LogScript` has the messages of scripts, mods, the console and LudoLens, `LogLudoLens` has information about the start and why it failed, and `LogCall` has monitored calls
- Every line is written at once and is still there after a crash. Times are local, the encoding is UTF-8
- The next time you inject, the last file is renamed to `<game>-backup-<date>.log`; the last 10 are kept for each game. A file that grows beyond 20 MB is replaced by a new one in the same way. If the same game runs twice at the same time, the second one writes to `<game>_2.log`
- Monitored calls can be very many and are not written by default. Turn them on in “Options” above the Log, where you can also open the file and the folder. The options apply to all games and are stored under `log` in `settings.json`: `calls` for whether calls are written, `lines` for how many lines the panel keeps
- After a normal end, the last line is `Log file closed`. Some Unity games end their process at once when they quit and leave no time for this line, so its absence does not have to mean a crash
- The game's own log is only collected from the moment the panel appears; for anything earlier, see the log file of the game (`Player.log` in Unity)

## Command line

```powershell
.\bin\ludolens-inject-x86.exe Townscaper.exe Placemaker.Maker
```

The class name at the end is optional; with it, the class is opened right at the start. Instead of it you can write:

- `--starting`: the process of the game has only just appeared. LudoLens waits for the engine to be ready and then sets up the mods, as when you start from the launcher.
- The file name of a script in `bin\scripts\` (such as `pick-object.lua`): runs it at the start.
- `--selftest`: runs a self-test of about 15 seconds without the interface and writes the results to `bin\ludolens-selftest.log`. If you copy `tests/selftest.lua` to `bin\scripts\` first, scripts are tested as well. In Unreal games it instead reads all objects, writes about 30,000 values back unchanged, changes a few dozen values and restores them, runs a few harmless functions, prints a few lines of text, calls a few dozen query functions of Blueprint function libraries with empty arguments to test the log, and then monitors several thousand functions at once for 5 seconds. This takes about 10 seconds, or 20–30 in levels with many objects, during which the game stands still for more than ten seconds.
- `--selftest-assets`: only tests what the “Game assets” page uses.

The command line injector has to have the same number of bits as the game.
