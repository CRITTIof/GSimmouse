# GSimmouse

GSimmouse 是一款独立的 Windows C++ 命令行工具：在桌面上绘制虚拟鼠标指针，并按 JSON 脚本执行移动、点击、拖拽、滚动、等待与轨迹。它不移动真实系统光标，支持 Direct2D 渲染，以及窗口消息、UI Automation 和 Chrome DevTools Protocol 后端。

## 功能

- `validate`：校验脚本结构与动作语义。
- `run`：执行脚本，可调节速度、尺寸、透明度、轨迹和用户活动策略。
- `backends`：列出当前可用的执行后端。
- `live`：实时模式，通过 stdin/stdout 逐条下发并立即执行动作（见 [docs/live-mode.md](docs/live-mode.md)）。
- 支持缓动、元素定位、取消、安全让行和 BMP 帧快照。
- 支持 `trace` 轨迹：圆、椭圆、圆弧、贝塞尔、点列、正弦波、螺旋、Lissajous、玫瑰线，以及以光标/屏幕中点为原点的自定义函数图像。

内置指针为 Mouse01。脚本尺寸可通过 `options.scale` 设置，也可由 `--scale` 覆盖；透明度可通过 `options.opacity` 或 `--opacity` 设置。

## 构建

需要 Windows、PowerShell 7、Visual Studio 2022 C++ Build Tools 和 Windows SDK。构建脚本会从 `assets/` 与 `schema/` 生成内嵌资源，并输出 `build/gsim-cpp.exe`。

```powershell
pwsh build.ps1
pwsh build.ps1 -DynamicCrt
```

默认使用静态 CRT（`/MT`），`-DynamicCrt` 使用动态 CRT（`/MD`）。

作为其他 C++ 项目的依赖时，先运行 `pwsh build.ps1` 生成内嵌资源，再使用 CMake 构建 `gsimmouse-core` 静态库：

```powershell
cmake -S . -B build/cmake
cmake --build build/cmake --config Release
cmake --install build/cmake --config Release --prefix dist/install
```

依赖方可包含 `include/gsimmouse/version.h` 获取版本号；CLI 仍由 `gsim-cpp` 目标提供。

## 使用

```powershell
build\gsim-cpp.exe backends
build\gsim-cpp.exe live --backend wm --live-idle-timeout 30000
build\gsim-cpp.exe validate samples\hello.json
build\gsim-cpp.exe run samples\hello.json
build\gsim-cpp.exe run samples\hello.json --scale 2 --opacity 0.55
build\gsim-cpp.exe run samples\hello.json --user-activity pause
build\gsim-cpp.exe run samples\browser-cdp.json --cdp-port 9222
build\gsim-cpp.exe run samples\swarm-demo.json --profile
build\gsim-cpp.exe run samples\swarm-demo.json --no-stagger --no-dcomp
```

CDP 示例需要以调试端口启动的 Edge 或 Chrome。运行 `--help` 查看命令和选项。退出码：`0` 成功、`2` 脚本无效、`3` 执行失败、`4` 环境不满足、`130` 用户取消。

## 验证

`samples/` 中的 JSON 文件可用 `validate` 检查。取消行为测试驱动可单独编译运行：

```powershell
cl /nologo /std:c++20 /O2 /MT /EHsc /utf-8 tests\cancel-test.cpp /Fe:tests\cancel-test.exe /link user32.lib
tests\cancel-test.exe "$PWD\build\gsim-cpp.exe" "$PWD\samples\still-demo.json" break
```

## 性能与诊断

覆盖层按固定 60Hz 节拍绘制与提交，普通运行不再空转等待。以下环境变量只影响诊断，不改变脚本语义：

- `GSIM_PROF=1`：退出时打印逐帧分段耗时（`[render-prof] frames=… avg: clear=… lines=… cursor=… enddraw=… total=… ms`），`--profile` 另打印每轨帧数与提交数。
- `GSIM_NOCACHE=1`：关闭窗口目标分类缓存，用于对比 `wm` 后端坐标命中开销。
- `GSIM_NOWIC=1`：强制回退到 DC 渲染目标，用于对比 WIC 内存位图路径。
- `GSIM_NO_DCOMP=1`：多轨回退到“每光标一个分层窗口”的旧呈现路径，用于对比合并合成层；也可用 `run … --no-dcomp` 只对本次运行生效。
- `GSIM_NO_STAGGER=1`：关闭“可见光标超过 8 个时把整屏合成节拍降到 30fps”的默认行为；也可用 `run … --no-stagger` 只对本次运行生效。

典型读数（2560×1440）：单光标稳定 60fps，每帧绘制约 0.41ms；多轨默认走合并合成层，16 轨（协议上限）同时活动时 30fps 整屏节拍下每次提交 0.65ms、峰值内存 144MB（旧的分层窗口路径同场景 CPU 2.45s、287MB）；合成层每次提交都整面清空重画，不按包围盒局部擦除，因此不会残留旧光标；蜂群 128 任务 / 16 并发名义 16.2s、实测 18.9s；`run --no-render --cancel-after 50` 的启动开销约 10ms。图形测试请始终加外部超时（如 `timeout 60 …`），避免窗口类进程在异常时长时间驻留。

## 项目结构

- `src/`：命令行入口、脚本解析与校验、时间轴、后端、渲染和 Windows 集成。
- `assets/`：构建时内嵌的 Mouse01 SVG。
- `schema/`：脚本 JSON Schema。
- `samples/`：示例脚本。
- `tests/`：取消路径测试驱动。
- `build.ps1`：生成内嵌资源并调用 MSVC 构建。

## 键盘模拟与按键显示

`keyDown` 与 `keyUp` 配对使用；`keyPress` 自动按下并抬起，`holdMs` 省略时取 `options.clickHoldMs`，受 `speed` 缩放。支持组合键、左右修饰键、字母数字、F1–F12、方向键、标点及数字小键盘。键名采用物理键代码，如 `KeyA`、`Digit1`、`ControlRight`、`NumpadEnter`；也接受 `A`、`0`、`Ctrl`、`Shift`、`Alt`、`Win`、`Esc` 等别名（修饰键别名表示左侧）。未知键、重复按下和未配对动作会校验失败。Fn 不支持。

```json
{
  "version": 1,
  "options": { "backend": "wm", "keyboardWindow": "目标窗口标题", "showKeys": true },
  "steps": [
    { "action": "keyDown", "key": "Ctrl" },
    { "action": "keyPress", "key": "KeyC", "holdMs": 300 },
    { "action": "keyUp", "key": "Ctrl" }
  ]
}
```

wm/uia 将键消息发给 `keyboardWindow` 标题包含指定文本的窗口内的焦点控件；省略该选项时，使用虚拟光标命中窗口内的焦点控件。按住期间固定接收窗口，抬键、取消和执行失败后的清理仍使用原接收窗口。工具不会主动抢焦点、移动真实光标或注入系统级输入。wm/uia 的消息模拟不改变目标线程的全局键盘状态，依赖 `GetKeyState`、Raw Input 或系统快捷键的程序可能不响应组合键；这类限制无法用普通窗口消息消除。后端还会为失败提供稳定类别：`target_unavailable`（目标失效）、`permission_denied`（权限/UIPI）、`transport`（CDP 或通信失败）、`possibly_sent`（连接中断时无法确认事件是否已到达）和 `unsupported`（后端能力不支持），供依赖方决定是否重试。

cdp 使用已连接页面的焦点元素，先用点击步骤或页面本身设置焦点。浏览器无需 `keyboardWindow`；使用 `options.cdpUrl` 选择页面。支持键盘事件的修饰键状态及按美式键盘映射的 Shift 字符输入，不实现输入法、任意 Unicode 文本输入或长按自动重复。

默认在主屏幕工作区底部中央显示当前脚本按住的键：半透明、无标题、置顶、鼠标穿透、不抢焦点。松开后移除键帽，无按键时隐藏。`options.showKeys=false` 只关闭按键窗口；`--no-render` 关闭所有覆盖窗口。只显示脚本模拟按键，不监听真实键盘。取消时会补发尚未释放的键；接收窗口销毁或连接失效会输出清理错误，用户取消仍返回 `130`。

使用 `--profile` 可输出绘制次数、分层窗口提交次数、绘制耗时和输入等待时间，用于依赖方压测。

键帽使用 ReiconFont v1.8.1，构建时内嵌，无需系统安装。字体、映射与 SIL OFL 1.1 许可位于 `assets/ReiconFont-*`。示例 `samples/keyboard-demo.json` 需先修改窗口标题，也可用 `run samples/keyboard-demo.json --dry-run` 查看计划。

```powershell
pwsh tests/run-keyboard-tests.ps1
pwsh tests/cdp-keyboard-test.ps1  # 需要 Microsoft Edge，使用独立无头测试窗口
```

## 限制

仅支持 Windows。`physical` 后端是兼容占位，当前版本无论是否传入 `--allow-physical` 都会拒绝执行，不会移动真实系统光标；多显示器与负坐标行为受实际桌面环境影响。

## 多鼠标并行

`mice` 可定义 1–16 只自绘鼠标，每只拥有独立颜色、起点、时间轴和输入后端；原有根 `steps` 脚本继续可用。根 `steps` 与 `mice` 只能选择一种。先运行纯移动示例：

```powershell
build\gsim-cpp.exe validate samples\multi-mouse.json
build\gsim-cpp.exe run samples\multi-mouse.json --dry-run
build\gsim-cpp.exe run samples\multi-mouse.json
```

每个轨道使用唯一 `id`、可选 `start: [x,y]`、`options` 和 `steps`。轨道选项继承根 `options`，可单独覆盖外观、倍速、`backend`、`keyboardWindow`、`cdpPort` 和 `cdpUrl`。命令行选项覆盖所有轨道。未指定主色时按 `colorSeed` 使用 Colors.cpp 的 HLS 随机方案自动分色；省略 `colorSeed` 会随机取种子，指定后可复现颜色。`userActivity`、`avoidUserCursor`、`conflictRadius` 和 `conflictTimeoutMs` 统一放在根选项。

画面同时运动；同一 Windows GUI 线程（可能包含多个窗口）或同一浏览器页面的输入按先到先服务排队，同刻按 `mice` 数组顺序。不同资源可以同时操作。鼠标按钮或键盘按住期间独占该资源，全部松开后释放；拖拽跨窗口仍发送到最初接收窗口。等待只冻结对应轨道，其他鼠标继续执行。持键事务中访问另一资源会明确报错；请先松开全部鼠标按钮和键盘按键。

冲突等待超过 `options.conflictTimeoutMs`（默认 5000，范围 100–60000 毫秒）时停止并尝试释放所有已按下的输入，退出码 3。取消仍返回 130，脚本错误 2，环境错误 4。暂停冻结全部轨道及冲突超时；避让真实鼠标只阻塞对应轨道，松开动作优先。仲裁只覆盖本次运行中的轨道，多个独立进程与真实用户不共享锁。窗口销毁或后端断开时会报告释放失败，不能保证目标收到补发消息。

按键小窗显示各轨当前模拟按键的合集（相同键帽合并）；`showKeys=false` 可单轨隐藏，`--no-render` 隐藏全部覆盖层。`--snapshot build\multi-mouse.bmp` 生成所有鼠标在名义时间轴中点的合成快照，不发送输入；实际冲突等待只在运行中发生。CDP 鼠标操作沿用元素目标方式，不支持坐标拖拽；wm/uia 仍受目标应用对窗口消息支持程度限制，不控制系统光标或主动切换前台窗口。

```powershell
pwsh tests/multi-mouse-validation.ps1
pwsh tests/run-multi-mouse-tests.ps1
```

## 自动鼠标组

在根或单轨 `options` 启用 `autoMouse`，每个显式鼠标成为一个组的初始鼠标：

```json
"autoMouse": {
  "enabled": true,
  "spawn": [500, 450],
  "maxCount": 8,
  "overflow": "replaceOldest"
}
```

每次显式 `move` 开始时比较组内全部存活鼠标及出现点到目标的欧几里得距离，最近的鼠标执行；出现点严格更近才生成新鼠标。相同距离优先当前执行者。后续点击、滚动、拖拽和键盘操作跟随选中鼠标，其他鼠标停留在原处；持有鼠标按钮或键盘按键时固定原执行者，全部释放后才允许切换。

`maxCount` 默认 8、范围 1–16，包含初始鼠标。满组时 `replaceOldest` 淘汰最早生成的派生鼠标再创建；`stopAdding` 停止新增并使用最近的已有成员。初始鼠标不会被淘汰。默认关闭功能；启用时必须提供 `spawn`。根配置按字段继承，单轨可覆盖或关闭。

```powershell
build\gsim-cpp.exe run samples\auto-mouse.json --dry-run
build\gsim-cpp.exe run samples\auto-mouse.json
pwsh tests/auto-mouse-validation.ps1
```

纯移动示例演示生成、初始鼠标复用和满组淘汰。完整规则和实现说明见 [自动鼠标组](docs/auto-mouse-design.md)。

## 动画与蜂群

`options.animations.enabled=true` 启用鼠标出入场渐变及零时间移动的双边缩放渐变，`fadeMs` 默认180、`teleportMs` 默认240毫秒。动画不推迟输入，按住按钮或键盘时不生成瞬移残影。

`options.trailMs` 和 `options.rippleMs` 分别控制轨迹保留时间与点击/滚动波纹寿命，范围均为 0–5000 毫秒。`options.cursor.trail`、`trailOpacity` 和 `trailWidth` 控制拖尾颜色、透明度和宽度；拖尾默认白色。`options.cursor.halo` 控制与光标同色的圆形光晕，默认开启，可写 `false` 或 `{enabled, radius, opacity}`（半径默认 22，按 1 倍缩放计）。左右移动的转向角随水平速度连续变化，范围 0°–20°。

蜂群以 `tasks` 替代 `steps` / `mice`，启用 `options.swarm.enabled`，每个任务包含唯一 `id`、工作点 `at` 与完整 `steps`。每只鼠标从随机屏幕边缘飞入，完成整个任务再飞出；任务内拖动固定同一鼠标与原接收窗口。并发上限默认12，飞行不发送输入，取消释放活动输入且不启动剩余任务。

```powershell
build\gsim-cpp.exe run samples\cursor-animation.json
build\gsim-cpp.exe run samples\swarm-demo.json
pwsh tests/swarm-validation.ps1
```

蜂群示例有80个任务、12路并行。配置、拖动冲突和取消规则详见 [动画与蜂群说明](docs/swarm-animation.md)。

### 自动化提示与默认值

默认动效全部开启。`options.automationNotice` 默认显示屏幕四边透明度渐变色条，并在顶部显示“自动化操作中”；色条从屏幕边缘向内透明度逐渐降低。可自定义 `text`、`color`、`opacity`、`width`、`topHeight` 和 `fontSize`，设置 `enabled:false` 可关闭；命令行可用 `--no-automation-notice` 临时关闭。

`move`、`wait`、`drag` 和 `trace` 省略时间参数时，分别使用 `options.defaultMoveMs`（400）、`options.defaultWaitMs`（250）、`options.defaultDragMs`（600）和 `options.defaultTraceMs`（1600）。轨迹用 `origin` 选择原点，用 `inject` 控制真实移动的注入方式，用 `window` 固定接收窗口；起点、表达式语法和 12 种形状详见 [docs/usage.md](docs/usage.md) 第 4.1 节。构建时会把 `config/defaults.json` 嵌入 EXE，发布后无需旁置配置文件。`defaults show` 查看生效配置，`defaults builtin` 查看内嵌配置，`defaults import <文件>` 导入当前用户覆盖，`defaults path` 显示覆盖文件位置，`defaults reset` 恢复内嵌值。`licenses` 查看随 EXE 内嵌的字体版权和许可。


详细使用说明见 [docs/usage.md](docs/usage.md)，作为其他项目前置集成见 [docs/integration-prerequisite.md](docs/integration-prerequisite.md)。

