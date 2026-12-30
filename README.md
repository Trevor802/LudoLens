# LudoLens

**English** | [简体中文](README.zh-CN.md)

LudoLens is an in-game debugger and mod framework for single-player Unity and Unreal games. Look inside a game while it runs, change it, and turn your changes into mods.

![The LudoLens panel](docs/panel.png)

## What it does

- **Inspect**: browse classes, objects and the scene hierarchy, edit values, call methods
- **Watch**: log method calls with arguments and call stacks, plot values as they change
- **Script**: write Lua in the built-in editor, with code completion and reload on save
- **Mod**: bring in models, textures, sounds and effects, and share mods as a zip
- **Saves**: back up and restore saved games
- **AI**: let your own Claude Code or Codex explore the game and write mods

Works with Unity (IL2CPP and Mono) and with many Unreal Engine 4 and 5 games, 32-bit and 64-bit, on Windows.

## Getting started

1. Download the zip from [Releases](../../releases) and unpack it, or [build it yourself](docs/development.md).
2. Open `LudoLens.exe`, pick a game and press **Start with LudoLens**, or **Inject** if it is already running.
3. In the game, press `Insert` to switch between the panel, a free cursor and the game.

## Before you use it

- **Single-player only.** LudoLens does not get around anti-cheat. Using it while anti-cheat is running can get your account banned, even offline.
- **Back up your saves.** Changes, scripts and mods can damage them or crash the game. Some games do not allow modding, so check their terms.
- **Only install mods you trust.** They can do anything the game can, including reading and writing your files.
- **Antivirus programs may complain**, because LudoLens injects a DLL and is not signed yet.
- **Privacy**: LudoLens collects nothing. If you turn on the AI features, your AI program sends what it reads from the game to its provider.

## Documentation

- [User guide](docs/guide.md)
- [Scripting and mods](docs/scripting.md)
- [Development](docs/development.md)

Found a security problem? See [SECURITY.md](SECURITY.md).

## License

[MIT](LICENSE). Third-party software is listed in [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt).

LudoLens is an independent project, not affiliated with or endorsed by Unity Technologies, Epic Games or any game developer or publisher. The name comes from Latin *ludo* (I play) and *lens*, with a nod to *Homo Ludens*.
