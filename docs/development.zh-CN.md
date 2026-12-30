# 开发说明

[English](development.md) | 简体中文

## 需要安装

- Windows 10 或 11
- [Git](https://git-scm.com/download/win)
- Visual Studio，或者免费的 [Build Tools](https://visualstudio.microsoft.com/downloads/)，安装时勾选“使用 C++ 的桌面开发”。Windows SDK 和 CMake 会一起装好。目前用 2026 版测试过

下面的命令都在 PowerShell 里、仓库文件夹下运行。如果提示禁止运行脚本，可以只在当前窗口里允许：

```powershell
Set-ExecutionPolicy -Scope Process Bypass
```

## 依赖

```powershell
.\tools\get_dependencies.ps1
```

会下载到 `third_party/`（不纳入版本管理），并逐个核对固定的提交编号或 SHA-256。已经有的文件夹不会动：

| 目录 | 内容 |
|---|---|
| `third_party/imgui` | Dear ImGui 1.93.1 源码 |
| `third_party/gum/x86`、`x64` | [Frida Gum devkit 17.32.1](https://github.com/frida/frida/releases/tag/17.32.1)（`frida-gum-devkit-17.32.1-windows-x86` 和 `-x86_64`，用来挂钩方法） |
| `third_party/lua` | [Lua 5.3.6](https://www.lua.org/ftp/lua-5.3.6.tar.gz) 源码（和 Cheat Engine 同为 5.3） |
| `third_party/ufbx` | [ufbx 0.25.0](https://github.com/ufbx/ufbx/tree/v0.25.0) 的 `ufbx.c`、`ufbx.h` 和 `LICENSE`（读 FBX） |

## 编译

```powershell
.\build.ps1
```

成品都在 `bin/`。未卸载时 DLL 被游戏占用，无法重新编译。

### 打包发布

```powershell
.\tools\release.ps1
```

在 `dist\` 里从头编译一份，只装 LudoLens 自带的文件，打成 `LudoLens-<版本>.zip`，并写出它的 SHA-256。不要直接打包 `bin\`，里面有自己的对话、日志、配置和 mod 数据。版本号在 `src/common/version.h`。

### 测试

```powershell
.\build.ps1 -Test
```

会在 `build\test\` 编译两种架构的测试并运行。运行时不要让游戏连着 LudoLens；有些测试会短暂打开窗口、播放声音。

### GitHub Actions

每次推送到 `main` 和每个 pull request，`.github/workflows/build.yml` 都会编译、测试两种架构并打包；只改文档时不运行，但改 `ai/` 里的会运行。发布包随那次运行保留 14 天。

要发布新版本，先改 `src/common/version.h` 并推送，再推送同样编号的标签，例如 `v0.1.0`。测试全部通过后，Releases 页会多一个**草稿**，附带 zip 和 SHA-256，由你自己检查后发布。

## 结构

| 路径 | 作用 |
|---|---|
| `src/runtime/runtime.h` | 与引擎无关的接口，界面和脚本只依赖它 |
| `src/runtime/managed_runtime.*` | 两种后端共用的实现，以及它们各自要提供的函数 |
| `src/runtime/il2cpp_runtime.cpp` | IL2CPP 特有的部分，使用 `GameAssembly.dll` 的导出函数 |
| `src/runtime/mono_runtime.cpp` | Mono 特有的部分，使用 `mono-2.0-bdwgc.dll` 的导出函数 |
| `src/runtime/mono/detour_image.*` | 为被挂钩的方法写出一个很小的 .NET 程序集，里面只有它的替身函数 |
| `src/runtime/unreal_runtime.cpp` | 虚幻引擎后端，直接读写内存里的数据，通过 `ProcessEvent` 执行函数，监听时解码参数 |
| `src/runtime/unreal/relay.*` | 代替被监听的虚幻引擎函数运行的中转函数 |
| `src/runtime/unreal/layout.*` | 找到虚幻引擎的名字表、对象表和各结构的偏移 |
| `src/agent/main_thread.*` | 把工作排队到游戏主线程 |
| `src/agent/early.*` | 随游戏一起启动时：等引擎就绪，让游戏停住，等 mod 装好 |
| `src/agent/ui.*` | 游戏内面板：透明画布 + ImGui（D3D11，经 DirectComposition 合成） |
| `src/agent/layout.h` | 面板的布局：哪些部分弹出、打开和有多大，以及怎么保存 |
| `src/agent/mouse.*` | 面板展开时不让游戏抢鼠标：代替游戏调用的几个 Windows 鼠标函数 |
| `src/agent/scene.*` | Unity 的场景层级，以及让游戏画出的线框；只依赖 `runtime.h` |
| `src/agent/ai_link.*`、`ai_tools.*` | 给 AI 用的连接（只限本机同一用户的命名管道）和工具，不依赖界面；`log_tap.h` 让面板和 AI 都能读到 Log |
| `src/agent/click_hint.*` | 点击模式的外框和提示：选中的对象、脚本等待的按键和点击；脚本和 mod 列表里也用它显示按键 |
| `src/agent/ai_chat.*`、`ai_speech.h`、`ai_claude.cpp`、`ai_codex.cpp`、`ai_programs.*`、`chat_history.*`、`chat_view.*` | 游戏里的聊天：在后台启动用户自己的 Claude Code（`-p`，流式 JSON）或 Codex（`app-server`，JSON-RPC），两种说话方式各一个文件；只给它 `ludolens-mcp.exe` 这一个工具来源，并用 `--game` 限定在这个游戏；放在一个作业对象里，和游戏一起结束。`script_test` 会自己扮演这两个程序来测试 |
| `src/mcp/` | `ludolens-mcp.exe`：由 AI 程序启动，用 MCP 和它通信（2026-07-28 版和之前靠 `initialize` 握手的版本），再经 `src/common/ai_pipe.h` 里的管道转给游戏；工具的说明在 `tools.h`，给 AI 的其他说明在 `ai/*.md`，由 `src/common/ai_prompt.h` 在运行时读取；截图由它自己拍（`capture.*`，用 Windows 的窗口捕捉），不经过游戏；资源的图片则由游戏给出像素，它转成 JPEG |
| `src/agent/favorites.*` | 收藏的类：读取、保存和匹配 |
| `src/common/settings.h` | 读写配置文件 |
| `src/agent/watch_memory.*` | 记住监听的方法和条件，下次恢复 |
| `src/agent/log_view.*` | Log 面板 |
| `src/agent/log_file.*` | 把 Log 写进文件；直接从 `Monitor` 得到每一条，不经过界面 |
| `src/agent/object_picker.*` | 选对象的弹窗，用于方法参数和引用类型的值 |
| `src/agent/sounds.*` | 播放脚本的声音（XAudio2，用 Media Foundation 读文件），不依赖引擎 |
| `src/agent/pins.*` | 变量监视的数据：读取、变化记录、曲线的点，以及对象销毁后找到接替它的对象，不依赖界面 |
| `src/agent/pin_view.*` | 变量监视的界面 |
| `src/agent/script_view.*` | 脚本列表 |
| `src/agent/mod_view.*` | mod 列表 |
| `src/agent/assets.*` | 资源文件：列出、改名、删除和生成缩略图，不依赖界面 |
| `src/agent/asset_view.*` | 资源列表 |
| `src/agent/game_assets.*` | 游戏自带的资源：按种类列出，取得图片和信息，从文件加载；分成小步在游戏主线程执行，不依赖界面 |
| `src/agent/saves_view.*`、`src/common/saves.*` | “存档”页；查找、备份和还原存档文件。存档和读档本身由 `lib/game-saves.lua` 和每个游戏的脚本完成 |
| `src/agent/game_asset_view.*` | “游戏资源”页 |
| `src/agent/folder_tree.h` | “游戏资源”页的文件夹树，不依赖界面 |
| `src/agent/code_hints.*` | 光标处的补全列表和参数提示，编辑器和控制台共用 |
| `src/agent/console_view.*` | 控制台的界面 |
| `src/agent/console_input.*` | 控制台的输入框 |
| `src/agent/console_output.*` | 控制台输入框上方的结果 |
| `src/agent/editor_view.*` | 代码编辑器的界面 |
| `src/agent/code_complete.*` | 代码补全：判断光标处在写什么、变量是什么类型，再从游戏里取出可选的名字 |
| `src/agent/lua_docs.*` | `Lens` 和 Lua 自带函数的参数与说明，供补全显示；新增 `Lens` 函数时要在这里加一行，两种引擎说法不同时各加一行 |
| `src/agent/code_text.*` | 编辑器的文本处理：语法高亮、缩进、注释和查找，不依赖界面 |
| `src/agent/actor_tree.*` | 虚幻引擎的场景层级：关卡、Actor 和附着关系 |
| `src/agent/actor_frame.*` | 虚幻引擎的线框：物体的范围、投影和遮挡，由面板画出来 |
| `src/agent/selftest.*` | 自检 |
| `src/hook/` | 挂钩任意函数，取得并修改参数和返回值；`hub` 让监听和多个脚本共用一个挂钩 |
| `src/script/host.*` | 扫描脚本和 mod 的文件夹，加载、热重载和停止脚本，记住启用了哪些 mod |
| `src/script/mods.*` | mod 的格式：读 `mod.json`，新建 mod |
| `src/script/folders.*` | 脚本和资源的文件夹：判断哪个文件夹属于当前游戏，读脚本开头的说明 |
| `src/script/script.*` | 两种语言共用的部分：查找成员、选择重载、挂钩和停止 |
| `src/script/lua_script.cpp`、`prelude.lua` | Lua：C++ 一侧和脚本一侧 |
| `src/script/lua_files.*` | 让 Lua 用 UTF-8 文件名打开文件 |
| `src/script/lua_memory.*` | Lua 的内存、模块和特征码函数 |
| `src/runtime/instance_filter.h` | 记住哪些实例的调用要显示 |
| `src/runtime/condition.*` | 监听条件：解析和判断，不依赖引擎 |
| `src/runtime/monitor.*` | 监听：计数、条件、限速、嵌套、记录缓冲 |
| `tests/` | 挂钩层、脚本、代码编辑器、收藏、监听条件和变量监视的测试，用 CMake 选项 `LUDOLENS_TESTS` 打开；`selftest.lua` 在真实游戏里运行；`mono_test` 不需要游戏，用法是 `mono_test <mono-2.0-bdwgc.dll> <MonoBleedingEdge 文件夹>`，两者都在 Unity 编辑器的安装目录里；第二个参数也可以是某个 Mono 游戏的 `Managed` 文件夹；`mcp_test.py <ludolens-mcp.exe> <script_test.exe>` 像 AI 程序那样测试 MCP，运行时不要连着游戏 |
| `examples/scripts/` | 附带的脚本，全部用英文写。编译时由 `tools/install_scripts.cmake` 放进 `bin\scripts\`，你改过或删掉的不会动。新增功能时在这里加一个示例；几个脚本共用的部分放在 `lib/` |
| `examples/mods/` | 附带的 mod，用同样的办法放进 `bin\mods\` |
| `src/launcher/` | 启动器 `LudoLens.exe`：`games.*` 查找装好的游戏，`icons.*` 取出它们的图标，`processes.*` 列出进程，`start.*` 启动游戏并等它的进程出现；调用对应位数的注入器 |
| `src/common/alive.h` | 面板运行时持有的标记，启动器据此判断是否已注入 |
| `src/common/json.h` | 读 JSON，允许注释和多余的逗号 |
| `src/common/obj_files.h` | 找出一个 OBJ 模型用到的 `.mtl` 和图片，导入时一起复制 |
| `src/common/language.h` | 界面文字：用 `tr("English", "中文")`，其他语言从 `languages/` 读取；`language_ui.h` 是语言下拉菜单和各语言的字体 |
| `languages/` | 其他语言的翻译，编译时放进 `bin\languages\`，你改过的不会动。改了界面文字后运行 `python tools/check_languages.py`，它列出缺少和多余的句子；加 `--fill` 会把它们补进文件，留空等翻译 |
| `assets/` | 图标；`make_icon.py` 用来重新生成（需要 Pillow） |
| `src/injector/` | 命令行注入器，也负责打开导入资源的对话框：放在单独的进程里，才不受游戏影响 |
| `src/injector/fbx.*` | 把 FBX 转成 GLB；也可以单独运行：`ludolens-inject-x64.exe --convert 模型.fbx 模型.glb` |
| `src/injector/pictures.cpp` | 把 FBX 用到的 TGA、TIFF 等图片转成 PNG |
| `examples/townscaper/` | 之前用 Frida 建造小镇的脚本 |

## 设计决定

- **界面是贴合游戏画面的透明画布**，有自己的线程，不挂钩游戏的渲染，所以游戏卡住时界面仍能操作。面板以外的区域不接收鼠标。也不把游戏窗口设为它的所有者，因为那会让两边的输入队列绑在一起。
- **执行方法默认排队到 Unity 主线程**，在两帧之间执行。
- **不做断点**：暂停会打乱时序和手感，所以只在游戏运行时观察，靠监听、脚本和实时改值调试。
- **线框由游戏自己画**，不画在面板的画布上：内置渲染管线里用 `Graphics.DrawMesh` 画两遍，靠深度测试分出实线和虚线。其他管线可能只画游戏自己的着色器，所以改用引擎的 `CommandBuffer`，它不经过管线：先把相机和线框之间的不透明模型画进自己的深度缓冲，再画实线和虚线，由一个临时的 Canvas 显示出来。靠着色器变形或镂空的物体按原始模型算遮挡，GPU 直接生成的物体不算。游戏裁剪掉这些命令时，改用相机换算出屏幕位置，全部画成实线，面板会注明；叠在屏幕上的界面总是这样画。REPLACED 的画面比例和相机报告的不同，单独做了修正（`scene.cpp` 里的 `fix_shape`）。加进游戏的东西都带隐藏标记，卸载时删除。
- **虚幻引擎的线框画在面板的画布上**：正式版游戏里，引擎自带的调试画线函数是空的。投影不自己推算视角和宽高比，而是让游戏投影摄像机前方的几个点，从结果得出换算关系，因此黑边、视角限制和正交摄像机都不用另外处理。
- **读取层级的工作分摊到多帧**，每帧约 2 毫秒，物体再多也不会让游戏明显卡顿。虚幻引擎的关卡没有在反射里登记自己有哪些 Actor，所以要分批看一遍所有对象，挑出直属于某个关卡的 Actor。类列表也这样每隔约 2 秒查一遍，每帧约 1.2 毫秒，只在有类加载或卸载时才更新。
- **挂钩用 Gum 改写函数入口，再由自己生成的代码调用原函数**，不改写返回地址，所以游戏抛出的异常能正常穿过。
- **Mono 里的挂钩由 Mono 自己编译的函数中转**：Mono 回溯栈时只认识自己编译的代码，遇到别的栈帧会跳过中间的 `catch`。这样也不必了解 Mono 各版本怎样传递结构体。很多游戏的 `System.Reflection.Emit` 是空壳，所以中转函数由我们直接按 .NET 文件格式写出来，再让 Mono 加载。Mono 不会卸载它们，每挂钩一次会多占一点内存，直到游戏退出。
- **虚幻引擎没有可以查询的导出函数**，所以在可写数据段里按内容认出名字表和对象表，再用每个游戏里都成立的事实推出偏移，例如 `Vector` 的 X、Y、Z 紧挨着，`Actor.RootComponent` 指向 `SceneComponent`。不写死地址，任何一条对不上就拒绝工作。各版本的差别（4.20 起对象表分块，4.23 起换了名字表，4.25 起属性不再是对象，5.0 起向量用 double）也这样判断，不看版本号，因为有的游戏不写。只有 Text 内部的位置是按实测版本写定的，读之前会先检查那里是不是字符串。读取都有保护，坏指针只会读出空值。执行函数用的 `UObject::ProcessEvent` 在虚函数表里的位置每个版本都不同，靠它同时检查函数的 `FUNC_Native` 和 `FUNC_HasOutParms` 两个标志认出来；找不到就只能看和改数字。文字的内存只能由引擎分配，所以调用引擎自己的 `KismetStringLibrary`、`KismetTextLibrary` 来创建，旧的不释放，每次改动会漏掉几十个字节。监听时，C++ 函数换掉 `UFunction::Func` 指针，不改机器码，所以函数再短也能监听，机器码相同的函数也不会混在一起；蓝图函数都由同一个解释函数执行，只挂一次，按栈帧里的 `Node` 区分。蓝图调用 C++ 函数时参数还没有算出来，是由函数自己边执行边从字节码里取的，所以由 LudoLens 解码字节码里的变量和常量，不会执行其中的任何代码。蓝图的运行错误在正式版里仍会抛出，只是没有人接收，所以挂钩抛出它的函数：它没有名字，靠“紧跟在使用 `Accessed None` 文字的代码后面被调用、并逐个通知接收者”这个特征认出来；认不出时会在 Log 里说明。
- **脚本代码都在游戏主线程执行**，由内置的 Lua 解释器运行；加载和停止由另一个线程负责，所以死循环也能从面板停掉。脚本只依赖 `runtime.h`，与具体后端无关。

## 还没做的

- 虚幻其他版本的骨骼动画。现在支持 4.26、4.27、5.3 和 5.4
