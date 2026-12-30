# Development

English | [简体中文](development.zh-CN.md)

## What you need

- Windows 10 or 11
- [Git](https://git-scm.com/download/win)
- Visual Studio or its free [Build Tools](https://visualstudio.microsoft.com/downloads/), with the workload **Desktop development with C++**. It brings the Windows SDK and CMake, too. Tested with version 2026

Run the commands below in PowerShell, in the folder of the repository. If Windows says that running scripts is disabled, allow it for this window only:

```powershell
Set-ExecutionPolicy -Scope Process Bypass
```

## Dependencies

```powershell
.\tools\get_dependencies.ps1
```

This downloads them into `third_party/`, which is not under version control, and checks each against a fixed commit or SHA-256. Folders that are already there are left alone:

| Folder | Contents |
|---|---|
| `third_party/imgui` | Source of Dear ImGui 1.93.1 |
| `third_party/gum/x86`, `x64` | [Frida Gum devkit 17.32.1](https://github.com/frida/frida/releases/tag/17.32.1) (`frida-gum-devkit-17.32.1-windows-x86` and `-x86_64`, used to hook methods) |
| `third_party/lua` | Source of [Lua 5.3.6](https://www.lua.org/ftp/lua-5.3.6.tar.gz) (5.3 like Cheat Engine) |
| `third_party/ufbx` | `ufbx.c`, `ufbx.h` and `LICENSE` of [ufbx 0.25.0](https://github.com/ufbx/ufbx/tree/v0.25.0) (reads FBX) |

## Building

```powershell
.\build.ps1
```

The results are in `bin/`. Until LudoLens is unloaded, the game uses the DLL and it cannot be built again.

### Making a release

```powershell
.\tools\release.ps1
```

This builds from scratch in `dist\`, with only the files that belong to LudoLens, packs them as `LudoLens-<version>.zip` and writes its SHA-256. Do not pack `bin\` itself: it has your own chats, logs, settings and data of mods. The version number is in `src/common/version.h`.

### Tests

```powershell
.\build.ps1 -Test
```

This builds the tests for both architectures in `build\test\` and runs them. No game may be connected to LudoLens meanwhile, and some of them briefly open windows and play sounds.

### GitHub Actions

`.github/workflows/build.yml` builds and tests both architectures and makes the package on every push to `main` and every pull request; changes to documents alone are left out, but not those in `ai/`. The package is kept with the run for 14 days.

To release a version, change it in `src/common/version.h`, push, then push a tag with the same number, such as `v0.1.0`. If all tests pass, this makes a **draft** on the Releases page, with the zip and its SHA-256. Look at it and publish it yourself.

## Structure

| Path | Purpose |
|---|---|
| `src/runtime/runtime.h` | The interface that is independent of the engine; the panel and scripts only depend on this |
| `src/runtime/managed_runtime.*` | What the two managed back ends share, and the functions each of them has to provide |
| `src/runtime/il2cpp_runtime.cpp` | The part for IL2CPP, using the exports of `GameAssembly.dll` |
| `src/runtime/mono_runtime.cpp` | The part for Mono, using the exports of `mono-2.0-bdwgc.dll` |
| `src/runtime/mono/detour_image.*` | Writes a tiny .NET assembly for a hooked method, with nothing but its stand-in |
| `src/runtime/unreal_runtime.cpp` | The Unreal back end: reads and writes data in memory directly, runs functions through `ProcessEvent`, decodes arguments when monitoring |
| `src/runtime/unreal/relay.*` | The relay that runs in place of a monitored Unreal function |
| `src/runtime/unreal/layout.*` | Finds the name table, the object table and the offsets of the structures in Unreal |
| `src/agent/main_thread.*` | Queues work for the main thread of the game |
| `src/agent/early.*` | When started together with the game: waits for the engine, holds the game, waits for the mods to be set up |
| `src/agent/ui.*` | The panel in the game: a transparent canvas and ImGui (D3D11, composed with DirectComposition) |
| `src/agent/layout.h` | The layout of the panel: which parts are taken out, open and how large, and how this is saved |
| `src/agent/mouse.*` | Keeps the game from taking the mouse while the panel is open: replaces the few Windows mouse functions that the game calls |
| `src/agent/scene.*` | The scene hierarchy of Unity, and the frame that the game draws; only depends on `runtime.h` |
| `src/agent/ai_link.*`, `ai_tools.*` | The connection for the AI (a named pipe for the same user on this computer only) and its tools, independent of the interface; `log_tap.h` lets both the panel and the AI read the Log |
| `src/agent/click_hint.*` | The border and hints of click mode: the selected object, and the keys and clicks scripts are waiting for; the lists of scripts and mods use it to show keys, too |
| `src/agent/ai_chat.*`, `ai_speech.h`, `ai_claude.cpp`, `ai_codex.cpp`, `ai_programs.*`, `chat_history.*`, `chat_view.*` | The chat in the game: starts the user's own Claude Code (`-p`, streamed JSON) or Codex (`app-server`, JSON-RPC) in the background, with one file for each way of talking. `ludolens-mcp.exe` is its only source of tools, limited to this game with `--game`. It is in a job object and ends with the game. `script_test` plays both programs itself to test this |
| `src/mcp/` | `ludolens-mcp.exe`: started by the AI program, talks MCP with it (the version of 2026-07-28 and the earlier ones with an `initialize` handshake) and passes everything on to the game through the pipe in `src/common/ai_pipe.h`. The descriptions of the tools are in `tools.h`; what the AI is told besides is in `ai/*.md`, read by `src/common/ai_prompt.h` while running. It takes screenshots itself (`capture.*`, with the window capture of Windows), without the game; for pictures of assets, the game provides the pixels and it makes a JPEG of them |
| `src/agent/favorites.*` | Favorite classes: reading, saving and matching |
| `src/common/settings.h` | Reads and writes the settings files |
| `src/agent/watch_memory.*` | Remembers monitored methods and conditions for the next time |
| `src/agent/log_view.*` | The Log panel |
| `src/agent/log_file.*` | Writes the Log to a file; gets every entry directly from `Monitor`, without the interface |
| `src/agent/object_picker.*` | The popup for choosing an object, for parameters and values of a reference type |
| `src/agent/sounds.*` | Plays the sounds of scripts (XAudio2, with Media Foundation to read files), independent of the engine |
| `src/agent/pins.*` | The data of watched variables: reading, the record of changes, the points of the curve, and finding the successor of a destroyed object; independent of the interface |
| `src/agent/pin_view.*` | The interface of Variables |
| `src/agent/script_view.*` | The list of scripts |
| `src/agent/mod_view.*` | The list of mods |
| `src/agent/assets.*` | Asset files: listing, renaming, deleting and making thumbnails; independent of the interface |
| `src/agent/asset_view.*` | The list of assets |
| `src/agent/game_assets.*` | The game's own assets: lists them by kind, gets pictures and details, loads them from files; runs in small steps on the main thread of the game, independent of the interface |
| `src/agent/saves_view.*`, `src/common/saves.*` | The “Saves” page; finding, backing up and restoring save files. Saving and loading itself is done by `lib/game-saves.lua` and the script for each game |
| `src/agent/game_asset_view.*` | The “Game assets” page |
| `src/agent/folder_tree.h` | The folder tree of the “Game assets” page, independent of the interface |
| `src/agent/code_hints.*` | The completion list and parameter hints at the cursor, shared by the editor and the console |
| `src/agent/console_view.*` | The interface of the console |
| `src/agent/console_input.*` | The input box of the console |
| `src/agent/console_output.*` | The results above the input box of the console |
| `src/agent/editor_view.*` | The interface of the code editor |
| `src/agent/code_complete.*` | Completion: works out what is being written at the cursor and the types of variables, then gets the possible names from the game |
| `src/agent/lua_docs.*` | Parameters and descriptions of the functions of `Lens` and Lua, shown in the completion. Add a line here for every new `Lens` function, or one for each engine if they differ |
| `src/agent/code_text.*` | The text handling of the editor: syntax colours, indentation, comments and searching; independent of the interface |
| `src/agent/actor_tree.*` | The scene hierarchy of Unreal: levels, actors and what is attached to what |
| `src/agent/actor_frame.*` | The frame in Unreal: size of the object, projection and what is covered; drawn by the panel |
| `src/agent/selftest.*` | The self-test |
| `src/hook/` | Hooks any function, and gets and changes arguments and return values; `hub` lets monitoring and several scripts share one hook |
| `src/script/host.*` | Scans the folders of scripts and mods; loads, reloads and stops scripts; remembers which mods are ticked |
| `src/script/mods.*` | The format of mods: reads `mod.json`, makes new mods |
| `src/script/folders.*` | Folders of scripts and assets: decides which one belongs to the current game, reads the description at the top of a script |
| `src/script/script.*` | The part that does not depend on the scripting language: finding members, choosing overloads, hooking and stopping |
| `src/script/lua_script.cpp`, `prelude.lua` | Lua: the C++ side and the script side |
| `src/script/lua_files.*` | Lets Lua open files with UTF-8 names |
| `src/script/lua_memory.*` | Memory, module and byte pattern functions for Lua |
| `src/runtime/instance_filter.h` | Remembers which instances' calls to show |
| `src/runtime/condition.*` | Conditions for monitoring: parsing and testing, independent of the engine |
| `src/runtime/monitor.*` | Monitoring: counts, conditions, rate limit, nesting and the buffer of records |
| `tests/` | Tests for hooks, scripts, the code editor, favorites, conditions and watched variables, turned on with the CMake option `LUDOLENS_TESTS`. `selftest.lua` runs in a real game. `mono_test` needs no game; run it as `mono_test <mono-2.0-bdwgc.dll> <MonoBleedingEdge folder>`, both of which are in the install folder of the Unity editor; the second argument can also be the `Managed` folder of a Mono game. `mcp_test.py <ludolens-mcp.exe> <script_test.exe>` tests MCP like an AI program would; do not have a game connected while it runs |
| `examples/scripts/` | The scripts that come with LudoLens, all in English. `tools/install_scripts.cmake` puts them into `bin\scripts\` when building, and leaves alone those you have changed or deleted. Add an example here for every new feature; what several scripts share is in `lib/` |
| `examples/mods/` | The mods that come with LudoLens, put into `bin\mods\` in the same way |
| `src/launcher/` | The launcher `LudoLens.exe`: `games.*` finds installed games, `icons.*` gets their icons, `processes.*` lists processes, `start.*` starts a game and waits for its process; it calls the injector with the matching number of bits |
| `src/common/alive.h` | A mark held while the panel runs, by which the launcher knows whether it is injected |
| `src/common/json.h` | Reads JSON, with comments and extra commas allowed |
| `src/common/obj_files.h` | Finds the `.mtl` and pictures that an OBJ model uses, to copy them along when importing |
| `src/common/language.h` | Texts of the interface: written as `tr("English", "中文")`, other languages are read from `languages/`; `language_ui.h` has the drop-down list and the fonts of the languages |
| `languages/` | Translations into other languages, put into `bin\languages\` when building, leaving alone those you have changed. After changing texts of the interface, run `python tools/check_languages.py`, which lists missing and superfluous ones; with `--fill` it adds them to the files, left empty for translation |
| `assets/` | The icon; `make_icon.py` makes it again (needs Pillow) |
| `src/injector/` | The command line injector, which also opens the dialog for importing assets: in a process of its own, the game cannot affect it |
| `src/injector/fbx.*` | Converts FBX to GLB; can also be run on its own: `ludolens-inject-x64.exe --convert model.fbx model.glb` |
| `src/injector/pictures.cpp` | Converts TGA, TIFF and other pictures used by an FBX to PNG |
| `examples/townscaper/` | Earlier scripts that built a town with Frida |

## Design decisions

- **The interface is a transparent canvas over the picture of the game**, with a thread of its own. The rendering of the game is not hooked, so the interface still works when the game hangs. Outside the panel it does not take the mouse. The game's window is not made its owner either, because that would tie the input queues of both together.
- **Methods are queued to the main thread of Unity by default** and run between two frames.
- **No breakpoints**: pausing upsets timing and feel, so LudoLens only observes while the game runs, and debugging is done with monitoring, scripts and changing values live.
- **The game draws the frame itself**; it is not drawn on the canvas of the panel. In the built-in render pipeline, `Graphics.DrawMesh` draws it twice, and the depth test separates solid from dashed lines. Other pipelines may only draw the game's own shaders, so there the engine's `CommandBuffer` is used, which does not go through the pipeline: the opaque models between the camera and the frame are first drawn into a depth buffer of its own, then the solid and the dashed lines, and a temporary Canvas shows the result. Objects that are deformed or cut out by shaders count with their original model, and objects generated on the GPU do not count. If the game has stripped these commands, the positions on the screen are calculated through the camera and all lines are solid, which the panel says; interfaces laid over the screen are always drawn this way. In REPLACED, the aspect ratio of the picture differs from what the camera reports, which is corrected separately (`fix_shape` in `scene.cpp`). Everything that is added to the game is marked as hidden and deleted when unloading.
- **In Unreal, the frame is drawn on the canvas of the panel**: in shipping games, the engine's debug drawing functions are empty. The projection is not worked out from field of view and aspect ratio. Instead, the game projects a few points in front of the camera, and the conversion is derived from the results, so black bars, limits of the field of view and orthographic cameras need no special treatment.
- **Reading the hierarchy is spread over many frames**, about 2 ms each, so the game does not stutter noticeably however many objects there are. Unreal levels do not register in reflection which actors they have, so all objects are gone through in portions to pick out the actors that belong directly to a level. The class list is checked in the same way about every 2 seconds, with about 1.2 ms per frame, and only updated when classes were loaded or unloaded.
- **Hooks use Gum to rewrite the entry of a function, and code of our own then calls the original**. The return address is not changed, so exceptions thrown by the game pass through correctly.
- **Hooks in Mono go through functions that Mono compiled itself**: when Mono walks the stack, it only knows code it has compiled, and with other frames it would skip a `catch` in between. This way we also need not know how each version of Mono passes structs. In many games `System.Reflection.Emit` is an empty shell, so we write the relay functions directly in the .NET file format and let Mono load them. Mono does not unload them, so each hook takes a little more memory until the game quits.
- **Unreal has no exports to ask**, so the name table and the object table are recognised by their contents in the writable data sections. Offsets are then derived from facts that hold in every game, such as X, Y and Z of a `Vector` lying next to each other and `Actor.RootComponent` pointing to a `SceneComponent`. No addresses are hard-coded, and if any of these does not fit, LudoLens refuses to work.
  - **Versions**: differences (the object table in chunks from 4.20, another name table from 4.23, properties that are no longer objects from 4.25, vectors with doubles from 5.0) are also found this way and not from the version number, because some games do not state it. Only positions inside Text are fixed according to tested versions; before reading, it is checked that there is a string. All reading is protected, and a bad pointer only gives an empty value.
  - **Running functions**: `UObject::ProcessEvent` is at a different place in the virtual table in every version. It is recognised by testing both flags `FUNC_Native` and `FUNC_HasOutParms` of a function; if it cannot be found, only looking and changing numbers is possible.
  - **Text**: only the engine can allocate memory for text, so its own `KismetStringLibrary` and `KismetTextLibrary` are called to make it. The old text is not freed, so each change leaks a few dozen bytes.
  - **Monitoring**: for C++ functions, the pointer `UFunction::Func` is replaced and no machine code is changed, so functions can be monitored however short they are, and those with the same machine code are not mixed up. All Blueprint functions are run by the same interpreter function, which is hooked once; `Node` in the stack frame tells them apart. When a Blueprint calls a C++ function, the arguments have not been worked out yet: the function takes them from the bytecode as it runs. LudoLens therefore decodes variables and constants in the bytecode itself, without running any of its code.
  - **Blueprint errors** are still raised in shipping games, but nobody receives them, so the function that raises them is hooked. It has no name and is recognised by being called right after the code that uses the text `Accessed None`, and by notifying its receivers one by one; if it is not recognised, the Log says so.
- **All script code runs on the main thread of the game**, in the built-in Lua interpreter. Another thread does the loading and stopping, so endless loops can also be stopped from the panel. Scripts only depend on `runtime.h` and not on a particular back end.

## Still to do

- Skeletal animation for other versions of Unreal. 4.26, 4.27, 5.3 and 5.4 are supported now
