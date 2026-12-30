# 脚本

[English](scripting.md) | 简体中文

脚本用 Lua 写，放在 `bin\scripts\`，扩展名为 `.lua`。在面板上方切换到“脚本和 Mod”页，勾选文件即运行；运行期间保存文件会自动重新加载。输出和错误都进 Log 面板，错误带文件名和行号；同时写进 `bin\logs\<游戏>.log`，游戏崩溃后也能看。

- 新版本有语法错误时不会加载，之前的版本继续运行。
- 新版本一开始执行就出错时，脚本会停下；改好保存后自动再次运行。
- 勾选会按游戏记住，下次注入时自动运行，取消勾选就不再运行。从 `LudoLens.exe` 启动游戏时，脚本在游戏刚开始时就运行，要注意的和 [mod](#mod) 一样。
- 停止或重新加载时，脚本装的挂钩和定时器会自动移除，但**它对游戏做的修改要由脚本自己还原**，见下面的 `onDisable`。
- 脚本陷入死循环时游戏会卡住，但面板还能用：取消勾选，约一秒后脚本会被强行停下。

## 脚本文件夹

“脚本”列表显示的就是 `bin\scripts\` 里的文件夹。上方的搜索框按文件名、文件夹和说明查找，可以写几个词，要全部符合；“Mod”列表的搜索框查名字、说明和作者。

| 文件夹 | 内容 |
|---|---|
| `General` | 适合任何游戏的脚本；其中 `Unity` 和 `Unreal` 里的只适合一种引擎 |
| 游戏名，例如 `Expedition 33` | 这个游戏的脚本。名字和 Steam 安装文件夹或游戏程序相同即可，不分大小写，也不管空格和标点。当前游戏的文件夹标着“当前游戏”，排在最前 |
| `lib` | 给 `require` 用的模块，不列出来 |

可以自己建文件夹、移动和改名。“新建脚本”会放进当前游戏的文件夹，没有就新建一个。脚本的第一行注释会作为说明显示在名字后面。点“删除”并确认后，脚本会先停止（照常运行 `onDisable`），文件再移到回收站，可以从那里还原。

第一次用建议从 `General/first-script.lua` 看起，然后是 `slow-motion.lua`（读写数值）、`game-speed.lua`（自己的界面和设置）、`object-info.lua`（点击）、`camera-position.lua`（定时器和执行方法）、`watch-calls.lua`（监听函数）。

附带的脚本可以直接改。更新 LudoLens 时，只更新你没改过的；改过的保留，删掉的不会再放回来。源文件在 [examples/scripts/](../examples/scripts/)。

## 脚本的结构

要分享给别人的脚本请按这个结构写。两个函数都可以省略，都在主线程运行：

```lua
local Time = Lens.class('UnityEngine.Time')
local before

function onEnable()        -- 勾选脚本时
  before = Time.timeScale
  Time.timeScale = 0.5
end

function onDisable()       -- 取消勾选时
  Time.timeScale = before
end
```

- 函数外面的代码先执行，适合查找类和写设置；修改游戏、装挂钩和定时器放进 `onEnable`。
- 保存修改、删除脚本文件和卸载面板时，也会先执行旧版本的 `onDisable`。直接关闭游戏时不会。
- `onEnable` 出错时脚本会停下，这时不执行 `onDisable`。
- `onDisable` 执行时脚本的挂钩还在。如果挂钩会改动你要还原的值，先移除它。
- `onDisable` 要在约两秒内完成，期间新建的定时器和 `queue` 不会再执行。游戏卡死时会跳过它，Log 里会有提示。
- Lua 里这两个函数不能写成 `local function`，否则找不到。

## 编辑器

点脚本旁边的“编辑”，或新建一个脚本，就会在右边的编辑器里打开；AI 聊天里带下划线的文件名也能点开。可以同时打开多个文件，每个文件一个标签，圆点表示有未保存的修改。用其他编辑器改也可以：没有未保存的修改时，内置编辑器会自动载入新内容，否则会让你选择保留哪一份。

| 按键 | 作用 |
|---|---|
| Ctrl+S | 保存；脚本正在运行时会重新加载 |
| F5 | 保存并运行 |
| Ctrl+F | 查找；回车下一个，Shift+回车上一个，Esc 关闭 |
| F3、Shift+F3 | 在代码里跳到下一个、上一个 |
| Tab、Shift+Tab | 缩进、减少缩进，可以选中多行 |
| Ctrl+/ | 注释或取消注释 |
| Ctrl+Z、Ctrl+Y | 撤销、重做 |

脚本出错时，出错的行会标红，点上方的错误信息可以跳过去。

### 补全和参数提示

打字时会自动弹出可选的名字，内容来自正在运行的游戏：

| 写到这里 | 列出 |
|---|---|
| `Lens.` | LudoLens 的函数和说明；`string.`、`math.` 等也一样 |
| `Lens.class('Pla` | 游戏里的类，不用写命名空间就能找到 |
| `Player.` | 类的静态字段和方法 |
| `player.`、`player:` | 对象的字段、属性和方法，包括继承来的；`:` 后面只列方法 |
| `Lens.hook(Player, '` | 可以挂钩的方法；有重载时会写出参数类型 |
| `call.self.`、`call.args[1].` | 挂钩回调里的对象和参数 |
| `require('` | `lib` 里适用于当前引擎的模块，以及模块里的函数 |

- `Tab` 采用选中的一项，`↑` `↓` 选择，`Esc` 关闭，也可以用鼠标点。`Enter` 在 `.`、`:` 和引号后面也能采用；写普通单词时仍然是换行，除非先用方向键选过。
- `Ctrl+Space` 随时打开列表。粘贴和移动光标不会弹出列表。
- 选中方法时会补上括号，并把前面的 `.` 改成 `:`。写参数时，上方显示参数的类型和名字，正在写的那个会变色。
- 编辑器靠代码本身判断变量的类型，例如 `Lens.class`、`Lens.instances`、字段、方法的返回值、`for` 循环和挂钩回调。自己写的函数返回什么，它判断不出来，这时只列出脚本里对这个变量用过的名字。
- 虚幻里还没加载的蓝图类没有成员可列，等游戏加载后再试。

## 控制台

面板底部的“控制台”执行一行 Lua，在“检查”页也能用，回车后结果直接显示在输入框上方，Log 里也有一份：

```
> Lens.class('UnityEngine.Time').timeScale
1.0
```

上方保留最近 200 条，右键可以复制或清空；连接的 AI 在控制台里运行的代码和结果也显示在这里。太长的结果会截短，完整内容在 Log 里。

输入时有和编辑器一样的[补全和参数提示](#补全和参数提示)，也认得之前几行定义的全局变量：执行过 `H = Lens.class('Player')` 之后，写 `H.` 就会列出它的成员。`Tab` 采用，`Esc` 关闭列表；`Enter` 始终是执行，不会采用列表里的项。

没有列表时，上下方向键翻看输入过的内容；有列表时用来选择。全局变量会保留（`local` 变量只在当前这一行有效），直到点“重置”；重置也会停下控制台里的死循环、挂钩和定时器。

## 类

```lua
local Player = Lens.class('Game.Player')  -- 全名，包括命名空间；内部类写 Outer.Inner
Player.Instance            -- 静态字段和属性
Player.maxHealth = 200
Player.Spawn(3)            -- 静态方法，用点
Player('name')             -- 创建对象并执行构造函数
Lens.instances(Player)     -- 所有实例，仅限继承自 UnityEngine.Object 的类
Lens.typeof(Player)        -- 对应的 System.Type，例如 go:GetComponent(Lens.typeof(Player))；虚幻里是类对象，例如 actor:K2_GetComponentsByClass(Lens.typeof(Mesh))
tostring(Player)           -- 全名
```

不用手写类名：在面板的类列表里右键一个类，选“复制类名”或“复制为 Lens.class('…')”。选中类后，不需要有实例，“字段”页就会列出它的对象有哪些字段；“方法”页勾选“包括继承来的”，可以看到全部方法。右键其中一个可复制名字，方法还可以选“复制调用写法”，得到 `Name(参数, …)`，前面自己加上对象和 `:`。

## 对象

```lua
local p = Lens.instances(Player)[1]
p.health = 100             -- 字段和属性，包括继承来的和私有的
p:TakeDamage(5)            -- 方法，用冒号
Lens.classof(p)            -- 它的类
tostring(p)                -- 和面板里显示的文字相同
p == q                     -- 是否为同一个对象
```

**数组和列表**：游戏里的数组下标从 0 开始。

| | 写法 |
|---|---|
| 取元素 | `a[i]` |
| 长度 | `#a` |
| 遍历 | `for i, x in pairs(a) do` |

`List` 之类带 `Count` 和索引器的集合也能这样遍历，取单个元素用 `get_Item(i)`。`Lens.instances` 返回的是普通的 Lua 表，从 1 开始，用 `ipairs`。

要传数组或给数组类型的字段赋值，直接写普通的列表，LudoLens 会新建一个数组（虚幻引擎的 `TArray` 也一样）：

```lua
mesh.vertices = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } }   -- Vector3[]
mesh.triangles = { 0, 1, 2 }                                -- int[]
```

- 数据很多时，可以改传一段字节，快得多：用 `string.pack` 等拼成的字符串，按数组元素在内存里的样子排列，例如每个 `Vector3` 是三个 `f`。只适用于数字和由数字组成的结构体。注意虚幻 5 的 `Vector` 是三个 `d`，虚幻 4 是三个 `f`。
- 列表中间不能有空缺（`nil`）。
- 有先后要求的赋值要分行写。`a.x, a.y = 1, 2` 这样的写法，Lua 不保证先后，实际往往从右往左。

脚本持有的对象不会被游戏回收。Unity 对象被销毁后仍可引用，但使用它会报错。

重载方法按参数自动选择。选得不对时写明参数类型，命名空间可省略：

```lua
Mathf['Max(Single,Single)'](1, 2)
```

**`ref` 和 `out` 参数**：`out` 参数不用传，`ref` 参数照常传入。它们的结果按顺序接在返回值后面；方法没有返回值时，就只有它们。

```lua
-- 多个返回值
local ok, number = Lens.class('System.Int32').TryParse('42')            -- true, 42
local value, speed = Mathf.SmoothDamp(now, target, speed, 0.3)           -- speed 是 ref 参数
```

几个重载只差 `out` 参数时，选参数少的那个；要用另一个就写明类型，引用类型的参数后面加 `&`：`['Raycast(Vector3,Vector3,RaycastHit&)']`。

## 值

| C# | Lua |
|---|---|
| 整数 | 整数；超过 2^63 的 `ulong` 会显示成负数 |
| 浮点数 | 浮点数 |
| `bool`、`string` | 对应的值 |
| `null` | `nil` |
| `char` | 数字；传入时也可以用单个字符 |
| 枚举 | 数字；传入时也可以用成员名，例如 `'Ground'` |
| 结构体 | 表 `{x = 1, y = 2, z = 3}`；传入时也可以写 `{1, 2, 3}` |
| 其他引用类型 | 对象 |

结构体是副本，所以改动后要写回去：

```lua
local pos = t.position
pos.y = pos.y + 1
t.position = pos           -- t.position.y = 5 不起作用
```

传入时要写全所有字段；只有引用类型的字段可以不写，表示 `null`。

## 挂钩

```lua
local hook = Lens.hook(Player, 'TakeDamage', {
  enter = function(call)   -- 方法执行之前
    print(call.self)       -- 所在的对象，静态方法为 nil
    call.args[1] = 0       -- 修改第一个参数
  end,
  leave = function(call)   -- 方法返回之后；抛出异常时不会执行
    call.result = 1        -- 修改返回值
  end,
})
hook.remove()
```

注意参数从 1 开始编号。只关心调用时可以直接传一个函数，相当于 `enter`。有重载时要写明参数类型。

- `enter` 和 `leave` 收到同一个 `call`，可以在上面存自己的数据。
- `ref`/`out` 参数显示和修改的是它指向的变量。
- 处理函数里调用被挂钩的方法，不会再次进入这个处理函数。
- 不能跳过原方法。
- 每次调用约多花 0.01 毫秒，每帧调用成千上万次的方法不适合挂钩。
- 和监听一样：编译时被内联的调用看不到，过短的方法不能挂钩。

## 事件

游戏对象的事件（例如按钮的点击）用 `Lens.on` 监听。它把监听加进这个对象自己的事件里，和游戏自己的代码一样，所以用鼠标、手柄还是键盘按下都能收到：

```lua
-- Unity
local click = Lens.on(button, 'onClick', function() print('clicked') end)       -- UnityEngine.UI.Button
Lens.on(slider, 'onValueChanged', function(value) print(value) end)             -- 事件的参数直接传给函数
click.remove()

-- 虚幻引擎
Lens.on(button, 'OnClicked', function() print('clicked') end)                   -- UMG.Button
Lens.on(actor, 'OnActorBeginOverlap', function(me, other) print(other) end)
```

- 第一个参数是一个对象，第二个是事件的名字，就是字段或属性的名字。只在主线程能用。
- 只收到这一个对象的事件。之后才生成的对象要另外监听：挂钩一个新对象出现时会调用的方法，在里面 `Lens.on`，不需要定时查找。做法见 `General/button-clicks.lua`：它把每个按钮的点击写进 Log，新按钮在虚幻里靠 `UMG.UserWidget` 的 `Construct` 得知，在 Unity 里靠 `UnityEngine.UI.Selectable` 的 `OnEnable`。
- 脚本停止时自动取消监听。
- **Unity**：`UnityEvent`、C# 的 `event` 和委托类型的字段都可以，但监听的函数不能有返回值。C# 的静态事件，第一个参数写类。带参数的 C# 事件（例如 `Action<Scene>`）在旧版 Unity 和一些 IL2CPP 游戏里无法监听，会报错说明，这时改用 `Lens.hook` 挂钩触发它的方法；`UnityEvent` 没有这个限制。
- **虚幻**：能看到的“MulticastDelegate”字段都可以。处理函数里不能修改事件的参数。
- 游戏给 `onClick` 换了一个新的事件对象时，要重新监听。

## 鼠标、按键和指向的物体

```lua
local hit = Lens.pick()                 -- 鼠标现在指着什么；没有时为 nil
local hit = Lens.pick(960, 540)         -- 或画面里的某一点，从左上角算起的像素

local click = Lens.onClick(function(hit)
  if hit then print(hit.object, hit.point.x, hit.distance) end
end)
Lens.onClick(print, { button = 'right', block = true })   -- 右键，并且不让游戏收到
Lens.onKey('F', function(hit) end)      -- 按下 F 时
Lens.onKey('WheelDown', function(hit) end)  -- 滚轮每向下滚一格；向上是 'WheelUp'
Lens.onKey('PadA', function(hit) end)   -- 手柄 A 键
Lens.onKey(';', function(hit) end)      -- 标点键直接写
Lens.onClick(print, { mode = 'click' }) -- 只在点击模式有效，游戏中点击不触发
Lens.onKey('F', print, { mode = 'game' }) -- 只在游戏中有效，点击模式和打开面板时不触发
click.remove()
```

| `hit` 的字段 | 内容 |
|---|---|
| `object` | 物体：Unity 是 `GameObject`，虚幻是 `Actor` |
| `component` | 命中的碰撞体或组件 |
| `point`、`normal` | 命中位置和表面朝向，世界坐标；虚幻的字段名是大写的 `X`、`Y`、`Z` |
| `distance` | 离摄像机多远：Unity 通常以米计，虚幻以厘米计 |

- 只能指到有碰撞的物体（3D 和 2D），不包括游戏界面。虚幻里隐藏的 Actor（例如空气墙）会跳过；Unity 里看不见的碰撞体仍会命中。
- 鼠标归游戏、又被锁住时（例如第一人称），指的是画面正中。
- 点在 LudoLens 的面板上、在面板里打字，或者游戏不在前台时，`onClick` 和 `onKey` 不触发。
- 按键名：字母、数字、`F1`–`F24`、`Space`、`Enter`、`Escape`、`Tab`、`Shift`、`Ctrl`、`Alt`、`Left`、`Up`、`Numpad0` 等，不分大小写，也可以写虚拟键码。按住不放只触发一次。`onClick` 的 `button` 是 `'left'`、`'right'` 或 `'middle'`；`onKey` 里鼠标键写作 `LButton`、`RButton`、`MButton`、`XButton1`、`XButton2`（后两个是侧键）。
- 标点键直接写它的字符，例如 `';'`、`'['`、`'-'`、`'/'`、`` '`' ``，按用户当前的键盘布局找到对应的键。按不按 Shift 都算，所以 `'~'` 和 `` '`' `` 是同一个键。需要常量时用 `VK_OEM_1`（美式键盘的 `;`）、`VK_OEM_PLUS`、`VK_OEM_COMMA`、`VK_OEM_MINUS`、`VK_OEM_PERIOD`、`VK_OEM_2`（`/`）、`VK_OEM_3`（`` ` ``）、`VK_OEM_4`（`[`）、`VK_OEM_5`（`\`）、`VK_OEM_6`（`]`）、`VK_OEM_7`（`'`）。
- 手柄（gamepad）也是按键，见下面的“手柄”。
- 滚轮（wheel）是 `onKey` 的 `'WheelUp'` 和 `'WheelDown'`，每滚一格触发一次，滚得快也不会漏；`block` 和 `mode` 同样有效。滚轮没有“按住”的状态，所以 `isKeyPressed`、`createHotkey` 和 `ImGui.KeyButton` 不支持它。要和别的键组合，在函数里再查一下，例如 `if isKeyPressed(VK_CONTROL) then`；见 `General/mouse-wheel.lua`。
- 加上 `block` 后游戏收不到这个键，脚本停止后恢复。少数游戏直接查询按键状态，这样拦不住。
- 面板和自由光标状态下，游戏收不到任何键盘和鼠标输入，不加 `block` 也一样；`onKey`、`onClick` 照常触发。想边玩边用热键，按 `Insert` 回到游戏状态。
- `mode` 决定什么时候有效，`onKey` 和 `onClick` 都能用：
  - 不写：随时有效，点击模式、游戏中和打开面板时都触发。
  - `'click'`：只在点击模式（自由光标状态）有效。点一下就放东西、改东西的脚本应该用它，否则玩的时候每次点击都会触发。这时游戏本来就收不到输入，所以 `block` 不起作用。
  - `'game'`：只在游戏中有效。适合冲刺、放技能这类玩法按键，在点击模式里点东西或打开面板时不会误触发。
- 点击模式下，画面顶部分组列出脚本在等的按键和点击：只在点击模式有效的、两种状态都有效的，和只在游戏中有效的；脚本和 mod 列表里也会显示。算在内的有 `onKey`、`onClick`、`createHotkey` 和 `createHotkeyEx`（后两个总是随时有效）；脚本自己用 `isKeyPressed` 查询的按键不会列出。
- 按键每约 15 毫秒检查一次，比这更短的点击可能漏掉。`Lens.pick` 只能在主线程使用。

### 手柄

```lua
Lens.onKey('PadY', function(hit) end, { block = true })    -- Y 键，并且不让游戏收到
Lens.onKey('PadRSUp', function(hit) end)                   -- 右摇杆往上推
createHotkey(f, VK_GAMEPAD_LEFT_SHOULDER, VK_GAMEPAD_A)    -- LB + A
local pad = Lens.gamepad()                                 -- 没有手柄时为 nil
if pad then print(pad.leftX, pad.leftY, pad.rightTrigger) end
```

| 按键名 | 常量 | 是哪个 |
|---|---|---|
| `PadA` `PadB` `PadX` `PadY` | `VK_GAMEPAD_A` … | 四个主键 |
| `PadLB` `PadRB` | `VK_GAMEPAD_LEFT_SHOULDER` … | 肩键 |
| `PadLT` `PadRT` | `VK_GAMEPAD_LEFT_TRIGGER` … | 扳机，按下约四成才算 |
| `PadUp` `PadDown` `PadLeft` `PadRight` | `VK_GAMEPAD_DPAD_UP` … | 十字键 |
| `PadStart` `PadBack` | `VK_GAMEPAD_MENU` `VK_GAMEPAD_VIEW` | 菜单键和视图键 |
| `PadLS` `PadRS` | `VK_GAMEPAD_LEFT_THUMBSTICK_BUTTON` … | 按下摇杆 |
| `PadLSUp` `PadLSDown` `PadLSLeft` `PadLSRight`，右摇杆是 `PadRS…` | `VK_GAMEPAD_LEFT_THUMBSTICK_UP` … | 摇杆推向一边，过半才算 |

- `Lens.gamepad()` 的 `leftX`、`leftY`、`rightX`、`rightY` 从 -1 到 1，右和上为正；`leftTrigger`、`rightTrigger` 从 0 到 1。松开时为 0，已去掉中间的死区。有多个手柄时，它读第一个，按键则任何一个都算。
- 支持 XInput 手柄，也就是 Xbox 手柄和兼容的；PlayStation、Switch 等手柄要开着 Steam 输入才行。中间的 Xbox 键不支持。刚插上的手柄最多过两秒才认到。
- `block` 只对用 XInput 读手柄的游戏有效。摇杆只拦写明的那个方向。
- 面板和自由光标状态只收走键盘和鼠标，手柄仍归游戏。所以手柄键写 `mode = 'click'` 时，游戏也会收到这个键。
- `ImGui.KeyButton` 也能选手柄键。`General/gamepad.lua` 显示手柄的状态，可以用来检查手柄。

### 在画面和面板里显示物体

```lua
Lens.show(hit.object)    -- 在面板里打开它，画出线框，并在层级里定位
Lens.frame(hit.object)   -- 只画线框，不打开面板
Lens.frame()             -- 去掉线框
```

同一时间只有一个线框。脚本停止时，它画的线框会自动去掉。

反过来，`Lens.selected()` 给出面板里现在选中的对象，没有时为 `nil`。用户随时会选别的，要继续用就先存进变量。

`Lens.draw` 画任意线条，两种引擎都能用，收起面板时也看得见：

```lua
-- 每条线六个数：从 x, y, z 到 x, y, z
local lines = Lens.draw({ 0, 0, 0, 0, 2, 0 }, { on = hit.object, color = 0xFF9030 })
lines.set({ 0, 0, 0, 0, 3, 0 })   -- 换成别的线；物体已经销毁时返回 false
lines.remove()                    -- 去掉
```

- 给了 `on`，坐标就以这个物体为准，线条跟着它移动、旋转和缩放；物体销毁后自动去掉。不给就是世界坐标。
- `color` 是 `0xRRGGBB`。线条不会被东西挡住，隔着墙也看得见。
- 一个画面最多画 30000 条。脚本停止时，它画的线条会自动去掉。
- 盒子、球、胶囊、凸包和网格的线条可以用 `lib/shape-lines.lua` 算出来。

## 自己的界面和设置

脚本和 mod 可以在面板里有自己的按钮、滑块和按键设置。写一个 `onDraw`，运行时它就显示在列表里这个脚本或 mod 的下面，用的是 [Dear ImGui](https://github.com/ocornut/imgui)：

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
  if ImGui.Button('Reset') then queue(reset) end        -- reset 会改动游戏，所以交给主线程
end
```

完整的例子见 `General/game-speed.lua`，mod 的见 `Example Signpost`。

### 保存设置

`Lens.config` 收下一张默认值的表，返回的表里是用户上次改过的值。给字段赋值就会保存，每个游戏分开记，在 `bin\config\games\<游戏>.json` 的 `options` 里。

- 值可以是数字、文字、`true` 或 `false`，不能是表。没写默认值的名字不能用，类型也不能变。
- 只保存和默认值不同的，所以 mod 更新后换了更好的默认值，没改过的用户也能用上。
- 改动后约一秒内写进文件，停止脚本时也会写。
- 设置记在 mod 的 `id` 下，没写 `id` 时是文件夹名；脚本是它的路径。这个名字改了，就会回到默认值。

### `onDraw` 里要注意的

- 它**和游戏同时运行，不能在里面使用游戏的对象**，否则会报错。要显示的内容先在挂钩或定时器里存进变量，要改游戏就用 `queue(函数)`。`sleep` 和 `synchronize` 也不能用。
- 界面看得见时，每秒大约执行 60 次；面板收起、切到别的页或折叠起来时不执行。所以不要靠它计时。
- 同一个脚本的挂钩和定时器要等它画完，游戏也就跟着等。普通的界面只要百分之几毫秒，几千行的表格要几毫秒。平均超过 2 毫秒时，Log 里会提醒一次。别的脚本不受影响。
- 出错，或者一次超过 0.2 秒，这个界面就停掉，原因写进 Log，脚本的其他部分照常运行。保存一下脚本就会重新加载。
- `BeginTable`、`TreeNode` 返回 `true` 时才要写对应的 `EndTable`、`TreePop`；`PushID` 和 `BeginDisabled` 总是要结束。

### 控件

带值的控件先返回新的值，再返回这次有没有改动。

| 函数 | 作用 |
|---|---|
| `Text(文字)`、`TextColored(0xRRGGBB, 文字)` | 文字 |
| `Button(名字)` | 按钮，点击时返回 `true` |
| `Checkbox(名字, 值)` | 勾选框 |
| `SliderFloat(名字, 值, 最小, 最大)`、`SliderInt(…)` | 滑块 |
| `InputText(名字, 文字)` | 输入框 |
| `Combo(名字, 第几个, {文字, …})` | 下拉列表，从 1 数起 |
| `KeyButton(名字, 键)` | 改按键：点一下，再按新的键，`Esc` 不改。值是 `VK_F6` 这样的键码。`Insert` 是面板自己的，不能选 |
| `SameLine()`、`Separator()`、`SeparatorText(文字)` | 接在同一行、横线、带标题的横线 |
| `CollapsingHeader(名字)`、`TreeNode(名字)` … `TreePop()` | 可以折叠的部分，展开时返回 `true` |
| `BeginTable(名字, 列数)`、`TableNextColumn()`、`EndTable()` | 表格 |
| `ProgressBar(0 到 1, 文字)`、`PlotLines(名字, {数字, …})` | 进度条、曲线 |
| `SetItemTooltip(文字)`、`SetNextItemWidth(几个字高)` | 前一个控件的提示、下一个控件的宽度 |
| `PushID(名字)` … `PopID()` | 区分名字相同的控件 |
| `BeginDisabled(是否)` … `EndDisabled()` | 变灰，不能点 |

两个控件名字相同时要加上 `##` 和不同的后缀，例如 `'Reset##2'`，后缀不会显示。这里没有的 ImGui 函数不能用。

## 虚幻引擎

写法相同，差别是：

```lua
local pawn = Lens.instances(Lens.class('Pawn'))[1]        -- 类名可以省略模块：Engine.Pawn
pawn.CustomTimeDilation = 0.5                             -- 字段
local p = pawn:K2_GetActorLocation()                      -- 函数；结构体的字段名是大写的 X、Y、Z
p.Z = p.Z + 100
pawn:K2_SetActorLocation(p, false, true)                  -- out 参数不用传，会跟在返回值后面
Lens.hook(Lens.class('BP_Player_C'), 'ReceiveTick', function(call) print(call.args[1]) end)
```

- 只能用引擎反射里登记过的字段和函数。
- 给结构体类型的**字段**赋值时，可以只写要改的几项，其余不变：`asset.Attenuation = { bSpatialize = true }`。传给函数时仍要写全。
- 类不能像 Unity 那样直接创建对象。要生成 Actor，调用引擎的 `BeginDeferredActorSpawnFromClass` 和 `FinishSpawningActor`，按类名生成见 `General/Unreal/spawn-by-name.lua`，照着场景里的 Actor 再生成一个见 `General/Unreal/spawn-actors.lua`。引擎没有复制 Actor 的函数，生成的是同一个类的新 Actor。不是 Actor 的对象用 `Lens.class('Engine.GameplayStatics').SpawnObject(类, 所属对象)` 创建。
- `Lens.class` 只能找到已加载的类。蓝图类没加载时，先用引擎的函数加载，再创建对象：

  ```lua
  local System = Lens.class('Engine.KismetSystemLibrary')
  local class = System.LoadClassAsset_Blocking('/Game/Enemies/BP_Enemy.BP_Enemy_C')   -- 没有这个类时为 nil
  ```

  得到的 `class` 直接传给需要类的函数，不用再套 `Lens.typeof`。完整例子见 `General/Unreal/load-and-spawn.lua`；路径可以在面板里查：没加载的蓝图类在类列表里是灰色的，右键“复制路径”。也可以用 `General/Unreal/list-blueprints.lua` 从引擎的资源目录（Asset Registry）里查。引擎会卸载没人用的类，所以每次创建前都加载一次，已加载时几乎不花时间。
- 软引用类型的参数（`TSoftObjectPtr`、`TSoftClassPtr`）传资源的完整路径，类的路径以 `_C` 结尾。
- 对象实现的 C++ 接口，其中的函数可以直接在对象上调用。
- 蓝图调用 C++ 函数时，挂钩里不能改参数，只能改返回值；太复杂的参数取不到，是 `nil`。
- 挂钩里拿到的数组、Set 和 Map 只在这次调用期间有效。
- 游戏换关卡时可能卸载蓝图类，回来时重新加载，这时旧的挂钩不再触发，Log 里会写一条“挂钩已失效”，要重新挂。可以挂钩一个不会卸载的 C++ 函数来得知新对象出现，例如界面用 `UMG.UserWidget` 的 `AddToViewport`，`call.self` 就是要显示的界面，然后在里面重新挂钩和 `Lens.on`，不需要定时查找。

## 资源

游戏自带的贴图、材质、模型和声音在“游戏资源”页浏览，右键“复制路径”得到能直接粘贴到脚本里的写法：

```lua
local rock = Lens.class('Engine.KismetSystemLibrary').LoadAsset_Blocking('/Game/Meshes/Rock.Rock')  -- 虚幻：没加载的也会加载
local rock = require('unity-assets').find('UnityEngine.Texture2D', 'Rock')                         -- Unity：只能找到已加载的，否则是 nil
```

Unity 运行时不保留路径，只能按类和名字找，同名的会得到其中一个，用 `all` 代替 `find` 可以得到全部，也可以在后面加条件来区分，例如 `find('UnityEngine.Texture2D', 'atlas0', { width = 1024, height = 2048 })`。脚本自动启动时第一个场景可能还没加载，所以要在用到时再取，不要写在脚本开头。选中一个资源后，`Lens.selected()` 就是它。在脚本里按类和名字查找的例子见 `General/list-assets.lua`；Unity 的 `Lens.instances` 只找场景里的对象，找资源要用 `Resources.FindObjectsOfTypeAll`。下面说的是你自己的文件。

自己的图片、模型、声音、AssetBundle 和 pak 放在 `bin\assets\`，和脚本一样分文件夹：`General` 是通用的，每个游戏各有一个。在“脚本和 Mod”页点“资源”：

- “导入”选文件，复制进当前游戏的文件夹，原文件不动。选 `.obj` 时，它用到的 `.mtl` 和图片会一起复制；选 `.fbx` 时，会转成一个 `.glb`，图片装在里面；选 `.pak` 时，旁边同名的 `.utoc` 和 `.ucas` 会一起复制。也可以自己把文件放进文件夹，列表会自动更新。
- “复制路径”得到能直接粘贴到脚本里的写法，例如 `Lens.assets .. '/Supraland/roof.png'`。改名、删除（移到回收站）和在资源管理器中显示在“...”或右键菜单里。

LudoLens 只管理这些文件，不会把它们放进游戏：读取、替换、还原，以及换关卡后重新替换，都由脚本来做。`Lens.assets` 是这个文件夹的完整路径，用 `/` 分隔，末尾没有 `/`。图片改了以后，保存一下脚本就会重新读取。

## Mod

mod 是一个做好的成品：一个文件夹，装着脚本和它要放进游戏的文件。`scripts\` 和 `assets\` 适合随手试东西，做成型了就放进 mod。每个 mod 是 `bin\mods\` 里的一个文件夹：

```
bin\mods\My House\
  mod.json      说明
  main.lua      勾选时运行
  lib\          给 require 用的模块，可以没有
  assets\       图片、模型等文件，可以没有
```

在“脚本和 Mod”页点“Mod”：

- “新建 mod…”会建好文件夹、`mod.json` 和 `main.lua`，并在编辑器里打开。
- 打勾启动，取消勾选停止；停止时运行 `onDisable()`，和普通脚本一样。勾选会按游戏记在 `bin\config\games\<游戏>.json` 里，下次在这个游戏里注入 LudoLens 时自动启动。`bin\scripts\` 里勾选的脚本也一样，记在同一个文件里；下面两条对它们同样适用。
- 从 `LudoLens.exe` 启动游戏时，mod 在游戏刚开始时就装好：在 Unity 游戏里早于第一个场景，所以能挂上游戏最早执行的方法，但这时还没有任何物体。要找物体的 mod 别只在 `onEnable` 里找一次，可以用定时器等它出现，或挂钩创建它的方法。这时出错停下的 mod，会在游戏开始运行后自动再试一次。
- 如果 mod 启动后 10 秒内游戏就结束了，下次不会自动启动这个游戏的任何 mod 和脚本，并在 Log 里说明，免得每次都崩溃。自己在这 10 秒内退出游戏也算，重新勾选就行。
- 展开一个 mod，可以看到它的脚本、`mod.json` 和资源，点文件就在编辑器里打开。点“资源”会切到资源列表并显示它的 `assets\`，“导入”会直接放进去。
- “...”里可以把整个文件夹移到回收站。
- 给别人用时，点“...”里的“导出 zip…”，选好保存的位置；对方用“安装 zip…”装上，见下面。整个文件夹都会打包，但不包括隐藏文件和名字以 `.` 开头的（例如 `.git`）。编辑器里没保存的修改不会包括在内。发布前先写好 `id`、`version` 和 `author`；每次发布新版都把 `version` 改大，对方才看得出是更新。

`mod.json` 的各项都可以不写，连整个文件也可以没有：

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

- `id` 是别的 mod 和设置认它的名字，只能用小写字母 `a-z`、数字、`-` 和 `_`，发布后就不要再改。不写时用文件夹名；写了以后，改文件夹名不会丢掉勾选和设置。两个文件夹里的 mod `id` 相同时都不运行，删掉一个就好。

- `games` 是适用的游戏，写法和脚本文件夹的名字一样：游戏的安装文件夹名或程序名，不分大小写和标点。空着或不写表示都适用；不适用的 mod 归在“其他游戏的”里，不能启动。
- `main` 不写时是 `main.lua`。
- 可以写 `//` 注释；不认识的项会被忽略。

### 安装 zip

在“Mod”页点“安装 zip…”并选择文件，会先显示这个 mod 的名字、版本、作者、说明、适用的游戏和还缺哪些依赖。点“安装”后才放进 `bin\mods\`，新装的 mod 要自己打勾启动。

- **更新**：已经装了同一个 mod（`id` 相同；没有 `id` 时看文件夹名）时，按钮变成“替换”，并显示两边的版本。原来的文件夹整个移到回收站，包括自己改过的文件；勾选、设置和 `Lens.data` 的数据都保留。正在运行的会先停下，换好后再启动。
- **zip 里的样子**：一个 zip 装一个 mod。`mod.json` 或 `main.lua` 可以直接在最外层，也可以在文件夹里，从 GitHub 下载的 zip 也行。
- **不能装的 zip**：有密码、文件损坏、超过 2 GB，或者里面的文件名会写到 mod 文件夹外面。
- 缺的依赖不会自动下载，要自己安装。
- mod 是程序，在电脑上什么都能做。安装前的检查只能发现坏掉的 zip，不能说明 mod 是安全的，所以只安装你信任的。

### 依赖别的 mod

`depends` 写明这个 mod 需要哪些 mod，左边是对方的 `id`，右边是版本要求：

| 写法 | 意思 |
|---|---|
| `"*"` | 任何版本 |
| `">=1.2"` | 1.2 或更新；还可以用 `>`、`<`、`<=` |
| `">=1.2 <2"` | 空格隔开的要求都要满足 |
| `"1.2"` | 正好是这个版本 |

`ludolens` 代表 LudoLens 自己：用了新版本才有的功能时，写 `"ludolens": ">=0.1"`，旧版本会说明原因，不启动这个 mod。版本号写在面板的“菜单”最下面。

版本按点隔开的数字比较，所以 1.10 比 1.9 新，`1.2-beta` 比 `1.2` 旧。

- **顺序**：被需要的先启动，等它的 `onEnable` 执行完才轮到这个 mod；停止时反过来。
- **勾选**：勾选一个 mod，会一起勾上它需要的。取消勾选被需要的那个，这个也会停下，再勾上就会恢复。
- **共用代码**：`require` 也会在它们的 `lib\` 里找，所以可以做一个只提供模块的 mod，`main.lua` 里只写一行注释。两个 mod 各有自己的变量，不能直接读对方的。
- **重新加载**：改了被需要的 mod，用到它的也会跟着重新加载。
- 缺少、版本不对、没启用或没能运行时，这个 mod 不启动，列表和 Log 里会写明原因。LudoLens 不会自动下载。

mod 里的脚本和普通脚本只有两点不同：

- `Lens.assets` 是这个 mod 自己的 `assets\`，所以换台电脑也不用改路径。
- `require` 依次在这个 mod 的文件夹、它的 `lib\`、它依赖的 mod 的 `lib\` 和 `scripts\lib\` 里找。LudoLens 自带的模块在最后一处，例如放置模型的 `unity-models` 和 `unreal-models`，所有 mod 都能用。

改动 mod 里任何一个脚本或 `mod.json`，都会重新加载整个 mod；`assets\` 里的文件不算，改完要保存一下脚本。

附带的 `Example Signpost` 是一个完整的例子：按 `U`（可以在面板里改）在鼠标指的地方放一个路牌，Unity 和虚幻引擎都能用。

## 导入图片

PNG 和 JPG 用引擎自己的函数读，得到的贴图可以交给任何需要贴图的函数。

```lua
-- Unity
local texture = Lens.class('UnityEngine.Texture2D')(2, 2)   -- 大小会变成图片的大小
local bytes = Lens.class('System.IO.File').ReadAllBytes(Lens.assets .. '/General/picture.png')
Lens.class('UnityEngine.ImageConversion').LoadImage(texture, bytes)   -- 读不了时返回 false

-- 虚幻引擎；第一个参数是场景里的任意对象
local texture = Lens.class('Engine.KismetRenderingLibrary').ImportFileAsTexture2D(actor, Lens.assets .. '/General/picture.png')
```

换掉物体的贴图见 `General/Unity/replace-texture.lua` 和 `General/Unreal/replace-texture.lua`：指着物体按 `T` 换上，按 `Y` 还原，脚本停止时全部还原。先把脚本开头的 `picture` 改成自己的图片。

要让图片在每个关卡里都自动换上，就写进脚本开头的 `always`，左边是物体的名字，右边是图片。按 `T` 之后，Log 里会给出可以直接粘贴的那一行。名字相同的物体会一起换掉。

- 不要把贴图存进变量，留到下一个关卡再用：没有物体在用的贴图会被引擎清掉。每次替换都从文件重新读。
- 关卡加载好的时机，Unity 靠挂钩 `SceneManager.Internal_SceneLoaded`；虚幻引擎靠定时器，每半秒看一次 `World` 的 `GameState` 和 `Levels` 有没有变，所以会晚一点换上。关卡加载之后才生成的物体不会自动换。

- 换的是材质里的一张贴图，图片怎么铺在物体上由模型决定。脚本按名字猜哪张是颜色，猜错时按 Log 里列出的名字改 `property`（Unity）或 `parameter`（虚幻）。颜色不来自贴图的物体看不出变化，例如 Townscaper 的房子。
- Unity 里看得见的物体可能和有碰撞的物体是分开的，这时 Log 会列出附近物体的名字，填到 `target` 里。
- 很多 Unity 游戏编译时去掉了 `ImageConversion.LoadImage`，只要引擎内部还有这个功能，LudoLens 就会补上它。补上的方法只能在脚本里调用，不能挂钩，面板里也看不到。

## 导入模型

把 Blender 等软件里做的、网上下载的或 AI 生成的模型放进游戏，用示例脚本 `General/Unity/import-model.lua` 或 `General/Unreal/import-model.lua`：

1. 准备一个 GLB、FBX 或 OBJ 文件。同一个模型有几种格式时优先用 GLB：图片就在文件里，不会丢。导出时坐标轴用默认的，选不选“三角面”都可以。
2. 在资源列表点“导入”，只选模型文件就行。FBX 会转成 GLB，脚本里写的是 `.glb`；原来的 FBX 不变，以后改了它要重新导入。
3. 点“复制路径”，贴到脚本开头的 `model`，再运行脚本。
4. 指着一个地方按 `J` 放上模型，按 `K` 拿走最后放的一个。脚本停止时全部拿走。

要让模型在每个关卡里自动出现，就写进脚本开头的 `always`。按 `J` 之后，Log 里会给出可以直接粘贴的那一行。`like` 是一个物体的名字，模型借用它的材质；关卡里没有这个物体，就不放。

- **材质是借来的**：游戏里只有它自己用到的着色器，所以脚本复制鼠标下那个物体的材质，再换上模型自己的颜色图片，没有图片就用它的颜色。法线、粗糙度、金属度、透明这些不会读取。模型看不见或样子奇怪时，多半是借来的材质不合适（例如点到了看不见的碰撞体），把 `likeName` 改成另一个物体的名字。
- **动画**：GLB 和 FBX 里的动画会自动循环播放。物体动画（风车、门）两种引擎都行；骨骼动画（人物）Unity 能播放，虚幻目前支持 4.26、4.27、5.3 和 5.4，见下面的[虚幻里的人物](#虚幻里的人物)。其他版本里姿势固定不动，Log 会说明。
  - 默认播放第一个。脚本开头的 `animation` 可以写名字或序号，写 `false` 就不播放；`always` 名单里每个模型也能单独写。文件里有哪些动画，放上模型时会写在 Log 里。
  - 变形动画（表情）不播放；换动画时直接切换，没有过渡。
  - 每个会动的部件和骨骼每帧都要算一次，40 根骨骼每帧大约 1–2 毫秒，同时放很多个角色会变卡。虚幻里的人物由引擎自己算，没有这个负担。
- **碰撞**：脚本开头的 `body` 有三种选择，`always` 里每个模型也能单独写：
  - `'still'`（默认）：固定不动，能站上去，能挡住别的东西。
  - `'loose'`：会掉落，能被推动，见[会掉落的模型](#会掉落的模型)。
  - `'none'`：没有碰撞，什么都能穿过去；`Lens.pick` 也指不到它。
  - 旁边的 `weight`、`friction` 和 `bounce` 是重量、摩擦和弹性，见[重量、摩擦和弹性](#重量摩擦和弹性)。
- **FBX 的图片**常常是单独的文件，要和 FBX 放在同一个文件夹，或放在旁边名字以 `texture`、`map`、`image` 开头的文件夹里。支持 PNG、JPG、TGA，以及 Windows 能读的 TIFF、BMP 等。找不到的会在导入时列出来，补齐后重新导入即可。碰撞用的形状（名字以 `UCX_`、`UBX_` 等开头）、较粗的 LOD 和隐藏的物体不会导入。
- **读不了的 GLB**：用 Draco 或 Meshopt 压缩过的，以及图片或数据放在文件外面的（`.gltf` 也属于这种）。脚本会在 Log 里说明，重新导出时关掉压缩、选 `.glb` 即可。
- 模型越大，读取越久，期间游戏会停住：GLB 30 万个点大约 1–2 秒，OBJ 4 万个点就要约 1 秒。
- 虚幻引擎靠 `ProceduralMeshComponent` 插件显示模型。游戏没带这个插件时，改用普通的 `StaticMesh`，但没有函数能给它设法线，所以显示时不受光照影响。

### 会掉落的模型

`General/Unity/drop-model.lua` 和 `General/Unreal/drop-model.lua`：指着一个地方按 `P`，模型从上方落下；指着它按 `O` 推一下；按 `K` 全部拿走。自己的脚本里，给 `models.make` 的最后几个参数传 `'loose'`，写法见 `unity-models.lua` 和 `unreal-models.lua`。

- 会动的物体，形状不能有凹陷，这是引擎的限制。每种材质的部分各包一层凸的外壳（最多 64 个点），所以椅子的腿和座位是同一种材质时，中间的空当会被填满；分成不同的材质就能保留。超过 16 个部分时，整个模型只用一层外壳。
- 人物用一个竖直的胶囊体，不会倒下。模型有动画时照常播放，但外壳保持静止时的形状。
- **Unity 的图层**：很多游戏里，某些图层的物体会互相穿过。脚本会查引擎的设置，选一个能落在地面上、又最能碰到会动的东西（例如主角）的图层；游戏删掉了这个查询函数时（例如 REPLACED），先在远处用小方块试出哪些图层能落地，约半秒后模型才开始掉落。还是穿过地面，就把 `drop-model.lua` 的 `layer` 改成别的数字。
- **2D 游戏**（例如 Hollow Knight）有另一套物理，脚本会自动改用 2D 的外壳，只在画面的平面里移动和旋转。固定不动的模型也一样。
- 玩家能不能推动它，取决于游戏的角色怎么写。Unity 的 `CharacterController` 自己不会推东西，要用脚本推。
- 游戏没带 `ProceduralMeshComponent` 插件时，虚幻里的外壳是一个方盒子。

### 重量、摩擦和弹性

`drop-model.lua` 和 `import-model.lua` 开头都有这三项，`always` 里每个模型也能单独写。写 `nil` 就用游戏原来的设置。

- `weight`：重量，单位是千克。只对会掉落的模型有用。重的东西落得不会更快，但更难被别的东西撞动。不写时，虚幻按体积算（边长 1 米的箱子约 178 千克，半米的约 37 千克）；Unity 不管大小都是 1 千克。
- `friction`：摩擦。`0` 像冰，推一下会一直滑；`1` 像橡胶，很快停下。
- `bounce`：弹性，从 `0` 到 `1`。`0` 不弹，`1` 几乎弹回原来的高度。

自己的脚本里，把 `models.make` 的 `body` 写成一张表：`{ 'loose', weight = 20, friction = 0.8, bounce = 0.3 }`。没提到的照旧。

- 摩擦本来由相碰的双方一起决定。脚本会让模型写的数字说了算，不管地面是什么材质；两个模型叠在一起时，由引擎从两边的数字里选一个。
- `drop-model.lua` 里 `push` 是推动后的速度，和重量无关，所以重的箱子按 `O` 也一样动。
- 旧版 Unity 做的 2D 游戏没有这个选择，脚本按你指着的那块地面换算；模型滑到别的地面上时，手感会有些不同。

### 碰撞回调

`General/Unity/watch-collisions.lua` 和 `General/Unreal/watch-collisions.lua`：指着一个物体按 `C`，之后有东西碰到它或离开它，Log 里就会写出来；再按一次停止。游戏自己的物体和脚本放进去的模型都可以。要做别的事（加分、生成物体），改脚本里打印的那几行；撞击时播放声音见[播放声音](#播放声音)。

**虚幻**：引擎会对每个 Actor 调用下面三个函数，直接挂 `Engine.Actor` 就能收到所有 Actor 的，不管蓝图有没有实现它们：

```lua
Lens.hook(Lens.class('Engine.Actor'), 'ReceiveHit', function(call)
  print(call.self, call.args[2], call.args[7].Z)   -- 自己、对方、冲量
end)
```

| 函数 | 什么时候 |
|---|---|
| `ReceiveHit` | 撞到挡住它的东西；一直压着时会反复调用 |
| `ReceiveActorBeginOverlap`、`ReceiveActorEndOverlap` | 穿得过去的东西进入、离开，例如触发区域 |

- 组件要先打开通知：物理推动的物体要 `SetNotifyRigidBodyCollision(true)` 才有 `ReceiveHit`；重叠事件要双方都 `SetGenerateOverlapEvents(true)`。示例脚本只会打开所指物体这一边的。
- 挂钩对所有 Actor 生效，关卡里有时每秒几百次，所以处理函数里要先判断是不是自己关心的物体。
- 其他“C++ 发出、由蓝图实现”的事件也能这样挂在声明它的类上，例如 `ReceiveTick`。蓝图调用父类的同名函数时不会再报告一次。

**Unity**：引擎只把 `OnCollisionEnter` 这类消息发给写了这个方法的 C# 类，所以脚本用 `lib/unity-collisions.lua`：

```lua
local collisions = require('unity-collisions')
local watch = collisions.watch(object, {
  began = function(contact) print(contact.object, contact.impulse) end,
  ended = function(contact) end,
})
watch.remove()
```

- `watch.exact` 为 `true` 时由引擎逐个报告接触，带位置 `point`、方向 `normal` 和力度 `impulse`。这需要 Unity 2022.3 或更新的版本、3D 物理，而且游戏没有删掉相关函数。
- 否则（旧版本、2D、触发区域，以及 REPLACED 这样删掉了函数的游戏）脚本每秒检查 50 次，没有位置和力度，2D 也没有方向；一碰就弹开的可能会漏掉。
- 只关心游戏自己的某个类时，直接挂它的 `OnCollisionEnter` 或 `OnTriggerEnter` 更简单。

### 碰撞预览

`General/Unity/show-collisions.lua` 和 `General/Unreal/show-collisions.lua` 把引擎真正用来碰撞的形状画成线条：

- `V`：显示所指物体的形状，再按一次隐藏。
- `B`：显示镜头附近 15 米内所有实心的形状；`N`：显示附近的触发区域。触发区域往往很大，把镜头也罩在里面，所以单独一个键。镜头离得很远的游戏（例如 REPLACED，约 95 米）里，`B` 和 `N` 什么也不显示，要把 `show-collisions.lua` 的 `radius` 改大，或者指着物体按 `V`。

| 颜色 | 含义 |
|---|---|
| 蓝 | 固定不动，或由游戏自己移动 |
| 橙 | 由物理推动，会掉落 |
| 黄 | 触发区域，能穿过去 |
| 灰 | 读不到形状，只画出外框 |

在自己的脚本里用：

```lua
local view = require('unity-shapes').view()   -- 虚幻用 'unreal-shapes'
view.toggle(object)
view.around(15, { zone = true })              -- 虚幻以厘米计；第二个参数不写就全部显示，nil 结束
view.remove()
```

- 地形不画。用显示模型的三角面做碰撞、而游戏又不让读取的网格，只有灰色外框。
- 最多同时显示 400 个碰撞体。虚幻里成片复制的物体（例如草和石头）只画离镜头最近的一些。
- 为了不拖慢游戏，形状分批读取：刚打开时要一两秒才画全，会动的人物多时，它们的线条会稍微落后。
- 有的 Unity 游戏删掉了读取 2D 触发区域标志的函数（例如 REPLACED），那里的 2D 触发区域也显示成实心的颜色。

### 虚幻里的人物

在虚幻 4.26、4.27、5.3 和 5.4 的游戏里，`import-model.lua` 会把带骨骼动画的 GLB 自动转换成引擎自己的格式：模型、骨架，以及每个动画各一个文件。不用装虚幻编辑器，也不用游戏的文件当模板。人物用自己的骨骼和动画，由引擎播放。

- 虚幻 5 的游戏有两种打包方式，看 `Paks` 文件夹里有没有 `.utoc` 文件。目前 5.3 只支持没有的，5.4 只支持有的；另一种还没有游戏可以测试，脚本会在 Log 里说明，人物显示出来但不动。
- 转换结果是一个 pak（5.4 还有同名的 `.utoc` 和 `.ucas`），放在 Windows 的临时文件夹里，名字以 `ludolens-` 开头。同一个模型在同一个游戏里只转换一次，删掉也没关系，下次会重新生成。分享时只要给 GLB 和脚本。
- 人物需要能用在骨骼上的材质。鼠标下的物体（例如地面）的材质不能用时，脚本会从游戏里另找一个，并写在 Log 里。脚本不只看名字，还会把四色图换到材质上量一下，颜色和位置都对的才用；最多找 3 秒，这时游戏会停一下。颜色不对时，把 `likeName` 改成游戏里某个人物的名字。
- 虚幻 5.4 的游戏通常自带引擎给 GLB 模型准备的材质（`/Interchange/gltf`），人物会优先用它。颜色、法线贴图、金属度和粗糙度、镂空（`MASK`）、半透明（`BLEND`）、双面、自发光和环境光遮蔽都按 GLB 里的来。自发光的亮度按文件里的数值，在阳光很强的关卡里会显得很弱，把 `import-model.lua` 里的 `glow` 改大即可，例如 30。
- 借用游戏的材质时，只有颜色来自 GLB，法线贴图、透明、双面和自发光等不起作用。
- 一个材质的几张贴图要用同一套 UV；用另一套的那张不读取，Log 会说明。
- 有些自动转换的 GLB（例如从 Fab 下载的）有一套空的 UV：每个点都在 (0, 0)，整个模型只有一种颜色，真正的 UV 在另一套里。遇到这种文件会自动改用另一套，Log 会说明；其他 UV 照文件里的来。
- 没有这个材质，而游戏的人物又都用虚拟贴图时，换不进别的图片，颜色会不对；形状和动作不受影响。Log 会提醒。
- 动画每秒存 30 帧，突然跳变的动作会有一帧的过渡。
- 骨骼的名字只保留英文字母、数字、空格、`_` 和 `-`，其他字符变成 `_`。
- 每个点最多跟随 4 根骨骼；一种材质最多用 255 根骨骼。
- 碰撞是一个竖直的胶囊体，不跟着动作变形，伸开的手臂在外面。没有布娃娃和动画之间的过渡，要由脚本来做。

自己的脚本里这样换动作：`local actor, player = models.make(...)`，然后 `player:play('Run', { loop = false, speed = 2 })`。

### 在空房间里看模型

游戏关卡里东西多、光线杂，模型还可能被挡住。下面两个脚本会在关卡上空 1 公里处搭一个空房间，带灯光和相机，结束后拆掉，并切回原来的画面。目前只支持虚幻：

- `General/Unreal/model-room.lua`：按 `R` 进出房间看模型，按 `N` 换下一个动画。
- `General/Unreal/test-characters.lua`：自动测试人物动画。逐个放上模型，把每根骨骼的位置和 GLB 里的对比，并截图，最后在 Log 里写出 `PASSED` 或 `FAILED`。结果和截图在 Windows 的临时文件夹里，名字以 `ludolens-test-` 开头。

玩家角色留在原地，游戏也不会暂停，所以先找个安全的地方。游戏在放过场动画时会一直抢回视角，等能操作角色了再用。房间用引擎自带的方块搭成，游戏没带时会在 Log 里说明。自己的脚本可以用 `scripts\lib\unreal-room.lua`，用法写在文件开头。

### 在自己的脚本里用

读文件的部分在 `scripts\lib\` 里，自己的脚本也能用：`model-files.lua` 读 GLB 和 OBJ，`model-animation.lua` 播放动画（`player:play('Run', { loop = false, speed = 2 })`，可以中途换），`json.lua` 读 JSON。用法写在各文件开头。

## 播放声音

`Lens.play` 播放自己的声音文件，两种引擎写法相同。声音由 LudoLens 直接播放，不经过游戏的声音系统，所以用 FMOD、Wwise 的游戏也能用。

```lua
Lens.play(Lens.assets .. '/General/click.wav')                                  -- 两边一样响
Lens.play(Lens.assets .. '/General/roar.mp3', { on = hit.object, volume = 0.8 }) -- 跟着物体走
local music = Lens.play(Lens.assets .. '/General/song.mp3', { loop = true })
music.set({ volume = 0.3, paused = true })   -- 已经放完时返回 false
music.playing()                              -- 还没放完为 true，暂停时也是
music.stop()
```

| 选项 | 含义 |
|---|---|
| `volume` | 音量，默认 1，最大 10 |
| `pitch` | 音高和速度，默认 1，从 0.05 到 4 |
| `loop` | 循环 |
| `paused` | 先不放，之后用 `set({ paused = false })` 开始 |
| `at` | 世界里的位置，例如 `hit.point` |
| `on` | 一个物体，声音跟着它走；和 `at` 只能写一个 |
| `near` | 这个距离以内最响，默认 2 米（虚幻写 200） |
| `far` | 从这个距离起听不到，默认 50 米（虚幻写 5000）；`near` 较大时是它的 25 倍 |
| `ear` | 从哪个物体的位置听，默认是镜头。左右总是按镜头的方向 |

`volume`、`pitch`、`paused` 和 `at` 播放时能用 `set` 改，其他的不行。

- **镜头很远的游戏**：横版和俯视游戏的镜头可能离人物几十米，声音会很轻或听不到，听不到时 Log 会说明。把玩家的物体写到 `ear`，或把 `near` 调大。
- **格式**：WAV、MP3、M4A 和 FLAC。不支持 OGG，要先转换。一个文件最长约 10 分钟，整个读进内存。需要无缝循环时用 WAV，MP3 的首尾常有一小段空白。
- 文件在后台读取，第一次播放会稍晚一点；用过的会留在内存里，文件改了会重新读。在 `at` 或 `on` 的位置播放，大约晚 0.05 秒。
- 最多同时放 64 个，再多就停掉最早的。脚本停止时，它的声音全部停止；物体销毁后，它的声音在原地放完，循环的立即停止。
- **不受游戏控制**：游戏里的音量设置、暂停、混响和隔墙变闷都不起作用。要在暂停时停下，由脚本调用 `set({ paused = true })`。需要这些时，用下面的 `game-sounds`。

示例：`General/play-sound.lua` 按 `M` 在鼠标指的地方播放，按 `L` 开关音乐；`General/Unity/hit-sounds.lua` 和 `General/Unreal/hit-sounds.lua` 指着物体按 `H`，它被撞到时会响，撞得越重越响，可以和 `drop-model.lua` 一起试。

### 用游戏自己的声音系统

`scripts\lib\game-sounds.lua` 让游戏来播放你的文件：隔着墙会变闷，跟着游戏的音量设置走。写法和 `Lens.play` 几乎一样，仅限 Lua。

```lua
local sounds = require('game-sounds')
local options = { on = hit.object, near = 3 }
local sound, problem = sounds.play(file, options)   -- 这个游戏做不到时为 nil 和原因
sound = sound or Lens.play(file, options)           -- 退回 LudoLens 自己播放
function onDisable() sounds.close() end             -- 一定要写，声音不会自己停
```

选项同上，没有 `ear`：从哪里听由游戏决定。另外多两个：

| 选项 | 含义 |
|---|---|
| `walls` | 写 `false` 时隔墙不变闷 |
| `group` | 归哪个音量设置管，例如 `'Music'`。不写时自动找音效那一组，`sounds.groups()` 列出全部名字 |

| 游戏 | 由什么播放 | 格式 |
|---|---|---|
| Unity | `AudioSource` | WAV、MP3、OGG |
| 用 FMOD 的 Unity 游戏 | FMOD | WAV、MP3、OGG、FLAC |
| 虚幻 | 引擎的媒体播放器 | WAV、MP3、M4A |

- **提前准备**：`sounds.load(file)` 先读好文件，第一次播放就不会晚。之后从调用到听见，FMOD 约 0.05 秒，Unity 约 0.12 秒，虚幻约 0.2 秒。撞击这类要立刻响的声音，用 `Lens.play` 更合适。
- **隔墙**：虚幻用引擎自带的遮挡。Unity 和 FMOD 没有，由脚本库每 0.1 秒查一次中间有没有不会动的碰撞体，2D 游戏也行；人物和会掉落的东西不算墙。
- **混响**：虚幻的声音会送进关卡的混响，Unity 的会受混响区域影响。FMOD 游戏的混响通常做在它自己的事件里，这里用不上。
- **听的位置不一定是镜头**：例如 REPLACED 的主菜单里，它离镜头 280 米。听不到时把 `near` 调大。
- 虚幻里，`on` 的物体没了，声音也马上停；其他情况在原地放完。
- 虚幻里正好在左侧 90 度的声音会偏到右边，差一点点就正常。引擎对游戏自己的声音也是这样。
- 用 Wwise 的游戏，以及去掉了这些功能的游戏，`play` 会返回 `nil` 和原因。

示例：`General/spatial-sound.lua` 指着一个地方按 `U`，放一个一直响的声音，绕着它走、躲到墙后听听看。

## 粒子效果

两个脚本库，两种引擎写法相同，仅限 Lua：借用游戏自己的特效，或者自己做粒子。

### 播放游戏自己的特效

`scripts\lib\game-effects.lua` 按名字播放游戏里已有的烟、火花、爆炸：

```lua
local effects = require('game-effects')
local names = effects.find('smoke')                      -- 名字里带 smoke 的；不写就是全部
local effect, problem = effects.play(names[1], { at = hit.point, size = 2 })   -- 失败时为 nil 和原因
effect.stop()                                            -- 不再冒新的，已有的慢慢消失
effect.remove()                                          -- 马上消失
function onDisable() effects.close() end                 -- 一定要写，有的特效不会自己停
```

| 选项 | 含义 |
|---|---|
| `at` / `on` | 固定在一个位置，或跟着一个物体；二选一。物体没了，特效也停 |
| `size` | 大小，1 是原样 |
| `turn` | 绕竖直方向转多少度 |
| `seconds` | 几秒后停。不写时，有的自己结束，有的一直放 |

- **Unity**：只有当前关卡里的，以及游戏已经读进内存的，换个关卡名单就变。复制时会去掉上面的脚本和碰撞体，所以靠脚本控制的特效可能不完整。
- **虚幻**：Cascade 和 Niagara 都行；游戏带着文件列表时，没加载的也能找到。有些特效要靠游戏传入参数才看得见，单独播放时什么都没有。

示例：`General/play-effects.lua` 按 `X` 换下一个特效（名字写进 Log），按 `G` 在鼠标指的地方播放。

### 自己做粒子

`scripts\lib\particles.lua` 由脚本计算每个粒子，画成始终朝向镜头的小图片：

```lua
local particles = require('particles')
local smoke, problem = particles.start({
  at = hit.point, rate = 20, seconds = 5, life = { 1, 2 }, size = { 0.2, 1 },
  colour = { { 0.6, 0.6, 0.6, 0 }, { 0.5, 0.5, 0.5, 0.5 }, { 0.3, 0.3, 0.3, 0 } },
})
smoke.at = { x, y, z }                       -- 移动出口；另有 stop、remove 和 playing，同上
function onDisable() particles.close() end
```

长度在 Unity 里是米，在虚幻里是厘米。`life`、`speed`、`spin` 可以写成 `{ 最小, 最大 }`，每个粒子随机取。

| 选项 | 含义 |
|---|---|
| `at` / `on` | 从哪里出来：一个位置，或一个物体；`radius` 是出口的半径 |
| `rate`、`burst` | 每秒几个；一次放出几个。至少写一个 |
| `seconds`、`most` | 几秒后停；同时最多几个，默认 300，上限 2000 |
| `life` | 每个存在几秒 |
| `speed`、`direction`、`spread` | 速度；方向，默认向上；散开多少度，180 是四面八方 |
| `gravity`、`drag`、`spin` | 每秒往下加快多少，负数往上飘；阻力，1 会在一秒里去掉大部分速度；每秒转多少度 |
| `size`、`colour` | 从出现到消失的变化，可以写两个以上。颜色是红、绿、蓝和不透明度，都是 0 到 1 |
| `picture` | 自己的 PNG，不写时是一个柔和的圆点 |
| `glow` | 叠加发亮，适合火和火花。只有部分 Unity 游戏有，其他游戏里没有效果 |
| `closer` | 往镜头方向挪多少，免得被地面挡住。2D 游戏里可能要大一些 |

- **数量**：几百个没问题。实测 300 个每帧约 0.3 毫秒，1000 个约 1 毫秒。
- **不会碰撞**：粒子会穿过墙和地面，也不受光照影响。
- 有泛光的游戏里，亮的颜色会更亮（例如 REPLACED），把颜色调暗一些即可。

示例：`General/own-particles.lua` 每按一次 `Z`，在鼠标指的地方依次放火花、烟和火。

## 存档

备份存档、还原后让游戏马上读取，都不用退出游戏。平时用面板的“存档”页就行：

- **存档并备份**：让游戏现在就存档，再备份一份。LudoLens 不判断现在适不适合存，例如战斗中或角色正在死亡；所以存之前会先自动备份原来的存档，存坏了就还原。**只备份**不让游戏存档，只复制现有的文件。
- **重新读取**：回到游戏上次存档的状态。改完数值后先存档、再重新读取，就能确认改动保留了下来。
- **还原**：在备份列表里点，之前的存档会先自动备份。`...` 里可以改名、打开文件夹和删除（移到回收站）。
- **更改位置**：没找到存档或找错了时，自己填文件夹和哪些文件算存档。
- 操作的结果写在 Log 里，以 `[存档]` 开头；游戏没有存档时，也写在那里。
- 游戏写入存档、脚本做了备份时，列表会自动更新。这靠 Windows 的文件夹变化通知，不轮询。
- **刷新**：重新查找，也会重新加载这个游戏的存档脚本，写脚本时有用。

也可以用按键或自己写脚本。勾选 `General/quick-save.lua` 后，`F6` 让游戏存档并备份，`F7` 回到最近一次手动备份；按键可以在这个脚本下面改。

```lua
local saves = require('game-saves')
saves.save(function(backup, problem) print(backup and backup.id or problem) end, 'Boss 前')
saves.restore(saves.backups()[1].id, function(done, problem) print(done and '回来了' or problem) end)
```

| 函数 | 作用 |
|---|---|
| `save(done, name)` | 让游戏现在存档，写完后备份；原来的存档会先自动备份 |
| `backup(done, name)` | 只备份现有的文件 |
| `restore(id, done)` | 还原一份备份并让游戏读取，之前的存档会先自动备份 |
| `reload(done)` | 重新读取当前存档，例如改完数值并存档之后 |
| `slots(done)` | 游戏里的存档和它们的信息，例如金币、时长 |
| `backups()`、`files()`、`place()` | 所有备份、算作存档的文件、存档的位置 |

这些操作要花几秒，前五个完成后调用 `done(结果)`，失败时是 `done(nil, 原因)`。同一时间只能进行一个，面板或别的脚本正在动存档时会等它完成，最多 10 秒。

- **不是即时存档**：读回来的是游戏自己会存的内容。Hollow Knight 总是回到长椅，Supraland 回到出发点，Expedition 33 回到存档时站的地方。
- **mod 的数据一起还原**：用 [`Lens.data`](#跟着存档走的数据) 存的内容也在备份里。没有这些数据的旧备份，还原后 mod 从初始值开始。
- **所有存档槽一起还原**：备份包含全部存档文件，还原后其他槽也会回到当时的状态，备份之后新建的存档会移走；备份时不算存档的文件不受影响。
- **备份的位置**：`bin\saves\<游戏>\<时间>\`，里面是原文件和说明 `backup.json`，不用 LudoLens 也能自己复制回去。自动备份只留最近 10 份，手动的不会自动删除。
- **出错时**：备份损坏、文件被占用或磁盘写满，都会放弃还原并恢复原样，同时说明原因。

### 让一个游戏支持存档和读档

怎么存档和读档，每个游戏都不同，由 `scripts\lib\saves\<游戏>.lua` 说明。附带 Hollow Knight、Supraland 和 Expedition 33 的，可以照着写。它返回一个表，每一项都可以省略：

| 项 | 含义 |
|---|---|
| `folder`、`files` | 存档在哪个文件夹、哪些文件算存档，例如 `{ 'user*.dat', '!*_old.dat' }`；`!` 表示排除。`folder` 省略时用引擎的默认位置 |
| `slots(wait)` | 返回 `{ { slot = 1, current = true, details = { { 'Geo', 300 } } } }` |
| `save(wait)` | 让游戏存档。直接调用游戏的函数就行，不用检查现在能不能存；文件有没有写、有没有写完由 `game-saves` 判断 |
| `leave(wait)` | 去一个游戏不会再写存档的地方，例如主菜单；不需要时省略 |
| `load(slot, wait)` | 读取存档，能操作角色时返回 |
| `current()` | 正在玩的存档槽，在主菜单时是 `nil`。给 `Lens.data` 用，要马上返回 |
| `follow(loaded)` | 挂钩游戏的读档函数，也包括从游戏自己的菜单读档。游戏一读档就调用 `loaded(slot, new, ready)`，要赶在它下一次存档之前；`new` 表示新游戏，`ready()` 在能操作角色后返回真 |

`wait(条件, 秒数)` 等到条件函数返回真，超时就算失败，默认 30 秒；`wait(0.5)` 只是等一会儿。等待时游戏照常运行，关卡可能已经换过，所以之后要重新取对象。

没有这个脚本的游戏也能备份和还原文件，但要自己在游戏菜单里读档，而且最好先回到主菜单再还原。这时 LudoLens 按 Steam 的云存档记录和引擎的默认位置去找；这只是推测，所以第一次还原前要确认。在“存档”页点还原时会问，脚本里这样写：

```lua
print(saves.place())                -- 先看对不对
Lens.saves.use(saves.place())       -- 对，就记进这个游戏的配置
Lens.saves.use { folder = 'D:/Game/Saves', files = { '*.sav' } }   -- 不对，就自己指定；Lens.saves.use() 忘掉它
```

文件夹里有游戏程序时必须写 `files`。存在注册表里（Unity 的 `PlayerPrefs`）或服务器上的进度不包括在内。用 Steam 云的游戏请**在游戏运行时还原**：退出时 Steam 会上传还原后的文件，被移走的存档也会从云端删掉。游戏没开时移走的文件，Steam 下次会重新下载回来。实测没有出现冲突提示；万一出现，选本地的那份。

`Lens.saves` 是底层函数，只处理文件：`find`、`place`、`use`、`files`、`list`、`backup`、`restore`、`rename(id, name)` 和 `remove(id)`（移到回收站）。失败时返回 `nil` 和原因；`backup` 返回 `false` 表示游戏正在写文件，稍后再试。

### 跟着存档走的数据

`Lens.data` 给 mod 或脚本一张表，它属于**正在玩的那个存档**：游戏存档时写入，游戏读档时换成那个存档的内容。适合放 mod 自己的进度，例如玩家放了哪些房子。设置请用 [`Lens.config`](#保存设置)，它和存档无关。

```lua
local data = Lens.data({ houses = {} }, function(data)
  -- 每次读完档、能操作角色时调用；脚本在游戏途中启动时也会调用一次
  for _, h in ipairs(data.houses) do build(h.x, h.y) end
end)

data.houses[#data.houses + 1] = { x = 10, y = 20 }   -- 直接改，不用另外保存
```

- 第一个参数是新存档的初始值，第二个函数可以省略。一个脚本只能用一次，要存的都放进这张表。
- **和游戏进度一样**：没存档就退出或读档，这段时间的改动也没有了。取消勾选 mod 超过 10 秒再勾上也是这样；只是改了代码重新加载，会接着用。
- 值可以是数字、文字、`true`、`false` 和由它们组成的表。表要么是从 1 开始、中间没有空缺的列表，要么用文字作键，例如 `t[tostring(id)]`。游戏对象存不了，要存它的名字或位置。有存不了的东西时，Log 会说明是哪一项，那一次就不写入。
- 读档后里面的内容会整个换掉，所以不要把 `data.houses` 长期存在别的变量里，每次从 `data` 取。
- 文件在 `saves\<游戏>\mods\<存档槽>\<mod 的 id>.json`，不会动游戏自己的存档，停用或删掉 mod 也不影响游戏。备份和还原时一起带上。Steam 云不会同步它们。
- 在游戏里删掉的存档，它的数据会留着；在同一个槽开新游戏时，从初始值重新开始。
- Supraland 菜单里的“备份”是游戏自己做的，读取它们时，mod 的数据仍是最近一次存档的。

知道读了哪个存档要靠下面说的游戏脚本，附带的三个都支持。其他游戏的所有存档共用一份数据，改动后约一秒写入；用“存档”页还原备份时，数据也会跟着退回去。

不想写代码的话，`General/save-notes.lua` 可以直接用：给每个存档写一句备注。

## 导入 AssetBundle（仅 Unity）

AssetBundle 是 Unity 编辑器打出来的包，能装下整个预制体：材质、着色器、动画、粒子、灯光、声音和碰撞体都在里面，不用像 GLB 那样借游戏的材质。代价是它跟 Unity 版本绑定，不是一份能给所有游戏用。只想放一个模型时，先考虑 GLB。

**打包**

1. 在 Log 或游戏 exe 的属性里看游戏用的 Unity 版本，装同一版本的编辑器；没有的话，用同系列的（例如都是 6000.0）。实测 6000.0.85 打的包，6000.0.61 和 6000.0.63 的游戏能读；2019.4 的游戏读不了 6000.0 的包。
2. 新建项目，渲染管线要和游戏一致（Built-in、URP 或 HDRP），否则材质会变成粉色或看不见。
3. 把 [examples/unity-editor/LudoLensBundle.cs](../examples/unity-editor/LudoLensBundle.cs) 放进项目的 `Assets\Editor\`。
4. 在 Project 窗口选中预制体，右键选 “Build LudoLens Bundle”，保存成 `.bundle`。32 位和 64 位游戏用同一个文件。

**放进游戏**：在资源列表导入，点“复制路径”，贴到 `General/Unity/load-bundle.lua` 开头的 `bundle`，再运行脚本。指着一个地方按 `N` 放上，按 `M` 拿走最后放的一个，脚本停止时全部拿走。Log 会列出包里有哪些物体，填到 `object` 里选用；也会给出可以粘贴到 `always` 的那一行，让它在每个关卡里自动出现。

- **打不开**时，Log 会写出打包用的版本和游戏的版本。编辑器比游戏新，多半读不了。
- **粉色或看不见**：游戏显示不了包里的着色器。脚本会自动改用鼠标下那个物体的材质，并尽量保留原来的颜色图片；想全部换成游戏的材质，把 `borrow` 改成 `true`。
- 2D 游戏分层显示，放上的物体会用鼠标下那个物体的图层，免得被前景盖住。
- **C# 脚本不会一起打包**。预制体上的组件，只有游戏里也有同名的类才能用；玩法请用 Lua 写。
- 包用到了另一个包里的东西时，把那个包写进 `needs`。装着整个场景的包不支持。
- 有的游戏编译时去掉了 `AssetBundle`（例如 Townscaper），没有办法读，请改用 GLB。只去掉一部分的（例如 REPLACED），脚本会自动改用剩下的函数。
- 同一个包不能同时被两个脚本打开。

自己的脚本可以用 `scripts\lib\unity-bundles.lua`，它也能取出贴图、声音等：`bundle:load('Roar', 'UnityEngine.AudioClip')`。用法写在文件开头；记得在 `onDisable` 里调用 `bundles.close()`。

## 导入 pak（仅虚幻）

pak 是虚幻编辑器打出来的包，材质、骨骼、动画、粒子、声音和蓝图都能装。只想放一个会动的人物时，先试 [GLB](#虚幻里的人物)，不用装编辑器；要用自己的材质、粒子或蓝图，才需要 pak。代价是它跟引擎版本绑定，不是一份能给所有游戏用。

**打包**（这几步按虚幻的规则写成，还没有用编辑器实际走过一遍）

1. 在面板里看游戏的引擎版本，装同一版本的编辑器，例如 4.27 的游戏就装 4.27。
2. 新建项目，**项目名必须和游戏的一样**：就是游戏文件夹里装着 `Content` 的那个文件夹名，例如 Supraland 是 `Supraland`，Deep Rock Galactic 是 `FSD`。名字不对时，Log 会写出两边的名字。
3. 自己的资源放进单独的文件夹，例如 `Content\MyMod\`，免得和游戏的文件重名。
4. 项目设置的 Packaging 里：打开 Use Pak File 和 Generate Chunks，关掉 Share Material Shader Code（否则材质的着色器不在包里）。游戏的 `Paks` 文件夹里有 `.utoc` 文件，就打开 Use Io Store，没有就关掉。不要设置加密和签名。
5. 在 `MyMod` 里建一个 Primary Asset Label，Chunk ID 填一个大的数字（例如 1001），勾选 Label Assets in My Directory，Cook Rule 选 Always Cook。
6. 打包 Windows 版，取出 `Paks` 里名字带 `pakchunk1001` 的文件。不要用 `pakchunk0`，里面还有项目设置和引擎的文件，会盖住游戏的。

**放进游戏**：在资源列表导入，点“复制路径”，贴到 `General/Unreal/load-pak.lua` 开头的 `pak`，再运行脚本。指着一个地方按 `N` 放上，按 `M` 拿走最后放的一个，脚本停止时全部拿走。Log 会列出包里的资源，填到 `asset` 里选用，人物的动画填到 `animation`；也会给出可以粘贴到 `always` 的那一行，让它在每个关卡里自动出现。

- 能放进关卡的是普通网格、骨骼网格和 Actor 的蓝图。其他资源用 `paks.load('/Game/MyMod/Roar')` 取出来，自己用。
- **打开了，却说没有这个资源**：多半是编辑器版本和游戏不同，或者路径写错。
- **引擎拒绝打开**：带 `.utoc` 的游戏（例如 Expedition 33）一定要有同名的 `.utoc` 和 `.ucas`，三个文件放在一起。这种包列不出资源，路径要自己写。
- 包打开后一直到游戏关闭才会放开，期间不能替换或删除文件。换了新的 pak，要重启游戏。
- 只支持 64 位游戏。签名过的游戏会拒绝没有签名的包。

自己的脚本可以用 `scripts\lib\unreal-paks.lua`，用法写在文件开头。它调用的是引擎的 `FCoreDelegates::MountPak`，脚本里写作 `Lens.class('Core.CoreDelegates').MountPak(完整路径, 优先级)`，成功时返回 `true`。引擎没有登记这个函数，是 LudoLens 找出来的，所以不能挂钩。

## 让你的 AI 来写（MCP）

你自己的 AI 可以连上正在运行的游戏：查类和对象，在控制台里试 Lua，写 mod、运行、看报错再改。

### 在游戏里聊天

1. 装好 Claude Code 或 Codex。用的是你自己的订阅账号，不需要 API key。已经在用它们的 VS Code 扩展或 Codex 应用，就不用再装。
2. 注入游戏后，点面板右上角的“AI”，再勾选“允许这台电脑上的 AI 程序使用 LudoLens”。默认关闭，选择会记住（`bin\config\settings.json`）。
3. 打字说你想要什么，例如“我落地时脚下冒一圈灰尘”，按 `Enter` 发送，`Shift+Enter` 换行。还没有登录时，聊天里会有“登录”按钮：它打开那个程序自己的登录，LudoLens 看不到你的账号。它做的每一步都会列出来，鼠标放上去可以看完整的代码；右键可以复制。

- 面板里选中了对象时，消息会附带它，可以直接说“把这个变大两倍”。不想附带就取消勾选。
- 它能截图看效果，但听不到声音，也看不出手感；不对时直接接着说，例如“声音太小”。
- “停止”会打断它，已经写好的 mod 和做过的改动还在。“新对话”让它忘记前面说过的话，之前的对话留在历史记录里。
- 点“AI”旁边的图钉，它会弹成小窗口，回到游戏后也能看到进度。
- **历史记录**：对话自动保存，每个游戏分开，点“历史记录”可以搜索标题、打开后接着聊，或删除（移到回收站）。AI 会读到前面说过的话，但不包括工具返回的内容；游戏可能已经变了，它需要时会重新查。对话是 `bin\chats\<游戏>\` 里的 JSON 文件，不加密。
- 卸载 LudoLens 或退出游戏，AI 就一起结束。mod 会留下。
- **选择 AI 程序、模型和思考强度**：在输入框下面选，下次还会记得。
  - 默认按那个程序自己的设置，也可以另选，只在这里生效，不会改动程序的设置。模型和强度的列表来自程序本身，有的模型不能选强度。
  - 思考强度越高越慢，也越费用量。
  - 对话中途可以换，换成另一个程序也行，它会读到前面说过的话。
- **订阅和 API key**：Claude Code 登录了订阅、环境变量里又有 `ANTHROPIC_API_KEY` 时，默认用订阅；想用 key，在程序的下拉框里勾选。设置了 `ANTHROPIC_BASE_URL`（别的服务）时照样用 key。Codex 按你登录的方式。按用量收费时，程序名后面会显示“API”。
- Claude Code 只有 LudoLens 的工具。Codex 关掉了执行命令、上网和你的其他 MCP，剩下的内置功能在只读沙箱里，不能修改文件；它用 LudoLens 写的 mod 不受影响。
- **显示“没有安装”**：LudoLens 会找官方安装程序、npm、WinGet、PATH，以及 VS Code、Cursor、Windsurf 的扩展。只装在 WSL 里的用不了，要在 Windows 里装一份。Claude 桌面应用不算，要装 Claude Code。
- 电脑上有几份 Codex 时，用最新的一份。旧版可能用不了现在的模型，这时会提示换模型或更新。

### 从游戏外的 AI 程序连接

Claude Code、Codex 等支持 MCP 的程序也可以连接：在 AI 聊天里点“连接…”，复制命令或设置给它用。只需做一次；以后游戏重启，AI 不用重新连接。

### 修改给 AI 的说明

给 AI 的说明是 `LudoLens.exe` 旁边 `ai` 文件夹里的两个 Markdown 文件，用任何文本编辑器都能改，不用重新编译 LudoLens：

| 文件 | 内容 | 谁会读到 | 什么时候生效 |
|---|---|---|---|
| `ai\modding.md` | 怎么写脚本和 mod | 所有 AI，包括从游戏外连接的 | AI 重新连接时 |
| `ai\chat.md` | 在聊天里怎么回答 | 只有游戏里的聊天 | 点“新对话”以后 |

新版本会带来自己的文件，所以改过的请自己留一份。文件不见了或是空的时，会有提示：游戏里的聊天不会启动；从游戏外连接的 AI 会被要求告诉你。每个工具各自的说明在程序里，因为它们必须和程序一致。

### 权限和工具

打开后，AI 能在游戏里执行任意 Lua，**这些代码能做游戏程序能做的任何事，包括读写你的文件**，所以只连你信任的 AI。想在它每次执行代码前确认，可以在 AI 程序里设置。改动可能进存档，重要的存档先备份。连接只对这台电脑上的同一个用户开放，不经过网络；但 AI 程序会把它读到的内容（类名、日志、脚本、游戏截图）发给它的服务商。

AI 用的工具：

| 工具 | 用途 |
|---|---|
| `status` | 哪个游戏、什么引擎、面板里选中了什么、有哪些 mod |
| `search`、`describe_class` | 按名字找类、方法、字段；看一个类的成员 |
| `find_objects`、`hierarchy`、`inspect` | 找对象、看场景层级、看对象现在的值 |
| `find_assets` | 按名字、种类搜索游戏自带的贴图、材质、模型、声音等，结果里带着能直接用在脚本里的 Lua。虚幻还能限定文件夹，并包括还没加载的；Unity 只有已加载的 |
| `view_asset` | 看一张贴图、精灵图或材质的图片，比如分清几张同名的贴图 |
| `run_lua` | 在控制台里执行一段 Lua，和你在控制台里输入的共用变量。默认最多 10 秒，超时会重置控制台 |
| `screenshot` | 拍游戏窗口，被别的窗口挡住也行，最小化时不行。可以先开始拍，再执行一段 Lua，然后在指定的毫秒数连拍最多 6 张，用来看一闪而过的效果；也可以等 Log 里出现某段文字才开始计时；也可以只拍一部分来放大。不包括面板和它画的线框，也不会拍到其他窗口 |
| `read_log` | 读 Log |
| `list_files`、`search_files`、`read_file` | 看 mod、附带脚本、资源列表和这份文档 |
| `create_mod`、`write_file`、`edit_file`、`set_running` | 新建 mod、写 mod 和脚本的文件、开关；会等到运行起来，并把报错告诉 AI |

写文件的工具只能写 `bin\mods\` 和 `bin\scripts\` 里的 `.lua`、`.json`、`.txt`、`.md`，不能删除文件（`run_lua` 不受这些限制）。你在面板里看得到它执行的代码和改动的结果。同时连着几个游戏时，AI 要说明用哪一个。游戏以管理员身份运行时，AI 程序也要以管理员身份运行。

## 线程和时间

脚本在 Unity 主线程运行，定时器也是。唯一的例外是挂钩：它在调用方法的线程上执行，在其他线程上使用 Unity 的对象会报错，这时用 `Lens.main(函数)` 转到主线程。

要每帧执行，就挂钩游戏里某个 `Update`。定时器见下一节。

## Cheat Engine 风格的函数

语言版本和 Cheat Engine 一样是 Lua 5.3。下列函数的名称和用法与 Cheat Engine 相同，操作的就是当前游戏，不需要先打开进程：

| 用途 | 函数 |
|---|---|
| 读内存 | `readByte` `readSmallInteger` `readInteger` `readQword` `readPointer` `readFloat` `readDouble` `readString` `readBytes` |
| 写内存 | 对应的 `write…` |
| 地址 | `getAddress` `getAddressSafe` `registerSymbol` `unregisterSymbol` `enumModules` `getModuleSize` |
| 特征码 | `AOBScan` `AOBScanUnique` `AOBScanModuleUnique` |
| 定时器 | `createTimer(毫秒, 函数)`；`createTimer()` 返回带 `Interval`、`OnTimer`、`Enabled`、`destroy()` 的定时器 |
| 按键 | `isKeyPressed` `createHotkey` `createHotkeyEx`，以及 `VK_F1` 等常量 |
| 线程 | `queue` `synchronize` `inMainThread` `sleep` |
| 其他 | `print` `showMessage` `getTickCount` `targetIs64Bit` |

地址可以是数字，也可以是文本：`'GameAssembly.dll+1A2B'`、`'[[game.dll+10]+20]+8'`、`'kernel32.Sleep'`。读不到时返回 `nil`，写不进时返回 `false`，不会让游戏崩溃。

和 Cheat Engine 不同的地方：

- `showMessage` 只写进 Log，不弹窗，否则游戏会停住。
- `sleep` 会让所在的线程停下，在主线程上就是让游戏停顿。要等待请用 `createTimer`。
- `AOBScan` 期间游戏会停顿。`AOBScanModuleUnique` 只找一个模块，快得多。
- 没有窗体、内存表、自动汇编、调试器和 `mono_…` 这几类函数，所以 CT 表里的脚本通常不能直接运行。查找类和方法请用 `Lens`。

`require('名称')` 加载和脚本同一个文件夹、`scripts\` 或 `scripts\lib\` 里的 `名称.lua`；放在 `lib` 里的不会出现在脚本列表中。修改模块不会触发重新加载，要保存一下使用它的脚本。为了不影响游戏，去掉了 `os.exit` 和加载 DLL 的功能。`io.open` 的文件名用 UTF-8，可以有中文。

## 目前不支持

- 没有编译出代码的泛型方法
- 在结构体上调用方法：结构体在脚本里只是数据
