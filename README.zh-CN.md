# LudoLens

[English](README.md) | **简体中文**

LudoLens 是单机游戏的调试器和 mod 框架，支持 Unity 和虚幻引擎。它直接在运行中的游戏里查看和修改内容，再把改动做成 mod。

![LudoLens 的面板](docs/panel.png)

## 能做什么

- **查看**：浏览类、对象和场景层级，修改数值，执行方法
- **监听**：记录方法调用的参数和调用栈，把数值的变化画成曲线
- **脚本**：在自带的编辑器里写 Lua，有代码补全，保存后自动重新加载
- **Mod**：加入模型、贴图、声音和特效，打包成 zip 分享
- **存档**：备份和还原游戏存档
- **AI**：让你自己的 Claude Code 或 Codex 研究游戏、编写 mod

支持 Windows 上的 Unity 游戏（IL2CPP 和 Mono）和许多虚幻 4、虚幻 5 游戏，32 位和 64 位都可以。

## 开始使用

1. 从 [Releases](../../releases) 下载 zip 并解压，或者[自己编译](docs/development.zh-CN.md)。
2. 打开 `LudoLens.exe`，选一个游戏，点“启动并注入”；已经在运行的点“注入”。
3. 在游戏里按 `Insert`，在面板、自由光标和游戏之间切换。

## 使用前请看

- **只用于单机游戏。** LudoLens 不会绕过反作弊。反作弊运行时使用，即使不联机也可能被封号。
- **先备份存档。** 改动、脚本和 mod 都可能弄坏存档或让游戏崩溃。有的游戏不允许修改，请先看它的用户协议。
- **只安装你信任的 mod。** 它们能做游戏程序能做的任何事，包括读写你的文件。
- **杀毒软件可能报警**，因为 LudoLens 会注入 DLL，目前也没有数字签名。
- **隐私**：LudoLens 不收集数据。打开 AI 功能后，AI 程序会把它从游戏里读到的内容发给它的服务商。

## 文档

- [使用说明](docs/guide.zh-CN.md)
- [脚本和 mod](docs/scripting.zh-CN.md)
- [开发说明](docs/development.zh-CN.md)

发现安全漏洞，请看 [SECURITY.md](SECURITY.md)。

## 许可证

[MIT](LICENSE)。第三方软件见 [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt)。

LudoLens 是独立项目，和 Unity Technologies、Epic Games 以及任何游戏的开发商、发行商都没有关系，也没有得到它们的认可。名字取自拉丁语 *ludo*（我玩）和 *lens*（透镜），也向 *Homo Ludens*（游戏的人）致意。
