# GSimmouse C++ CLI

GSimmouse 的独立 C++ 实现：在屏幕上绘制一只不干扰用户的虚拟鼠标，按 JSON 脚本执行移动、点击、拖拽、滚动，
并用系统组件（Direct2D / UI Automation / WinHTTP）完成渲染与注入，发布为**零运行时依赖的单文件**。

这是完成 C# → Rust → C++ 体积对照后保留的实现：功能覆盖原 CLI 的脚本协议、三种后端、Schema 校验与全部动作。

## 体积（实测）

| 项 | 数值 |
| --- | --- |
| 单文件 | **569,856 B（556.5 KB）** |
| zip | **271.0 KB** |
| 动态依赖 | `d2d1 / USER32 / GDI32 / ole32 / OLEAUT32 / ADVAPI32 / WINHTTP / KERNEL32` |
| 冷启动（`validate`） | 16ms（中位） |
| 运行帧耗时 | 平均 2.8–3.9ms/帧（512×512 画布，渲染 + ULW 提交） |

对照：C# CLI 裁剪自包含 29.1MB / 23.9MB zip，框架依赖 15.6MB / 6.3MB（还要装 Desktop Runtime），
Rust 完整版 2.78MB / 1.14MB。**本实现比 C# 自包含小约 52 倍，比 Rust 完整版小约 5 倍。**

## 造型与尺寸

- **Mouse01 是唯一内置造型**：脚本里的 `shape: "classic"` 与 `"mouse01"` 等价，
  默认就是 Mouse01（按高度 24px 归一化，尖端在 (0,0)）。
- 尺寸通过 `scale` 调整：`--scale 0.5–3`，或脚本 `options.scale`；命令行优先。
- 透明度：`--opacity 0–1`，或 `options.opacity`。

| 默认（scale 1） | `--scale 2 --opacity 0.55` |
| --- | --- |
| ![默认](docs/cursor-default.png) | ![放大](docs/cursor-scaled.png) |

真实桌面合成（512×512 覆盖窗口，截屏）：

![屏幕上合成](docs/overlay-on-screen.png)

## 命令行可调项审计

| 可通过命令行调整 | 只能写在脚本里 |
| --- | --- |
| `--backend wm/uia/cdp/auto` | `options.easing`（默认缓动） |
| `--speed 0.1–10` | `options.cursor.primary/secondary/outline/outlineWidth` |
| `--scale 0.5–3` | `options.avoidUserCursor` / `conflictRadius` |
| `--opacity 0–1` | `options.stopOnError` |
| `--no-trail` | `options.clickHoldMs` / `doubleClickIntervalMs` |
| `--user-activity ignore/pause/cancel` | `options.cdpUrl` |
| `--cdp-port <端口>` | 各步骤自己的 `easing` / `label` / `target` |

原则：**运行时想调的**（后端、速度、尺寸、透明度、让行策略、CDP 端口、轨迹）都给了命令行；
**内容与风格**（配色、描边宽度、按住时长、失败策略）留在脚本里，避免命令行膨胀。

`--cancel-after <ms>` 是仅用于取消测试的钩子，没有列进 `--help`。

## 已实现

| 类别 | 内容 |
| --- | --- |
| 动作 | `move` / `click`（count、button、holdMs、target）/ `down` / `up` / `drag`（from、to、duration、easing）/ `scroll`（dx、dy、target）/ `wait` |
| 缓动 | 8 个内置预设 + `{ type: cubicBezier, points: [...] }`（牛顿迭代 + 二分兜底，支持回弹） |
| 校验 | 内嵌 JSON Schema 2020-12 子集 + 语义校验（down/up 配对、10 分钟上限、目标与后端冲突、physical 警告） |
| 外观 | Mouse01 造型、`#RRGGBB` / `#AARRGGBB`、渐变、描边宽度、`scale`、`opacity` |
| 特效 | 260ms/24 采样轨迹、点击/滚动波纹、按下缩小、拖拽远阴影、滚轮指示 |
| 后端 | `wm`（PostMessage，含双击/滚轮/拖拽补帧）、`uia`（AutomationId/Name + InvokePattern）、`cdp`（WebSocket + Runtime.evaluate + Input.dispatchMouseEvent），`auto` 按目标自动选择 |
| 元素目标 | 播放前解析成坐标驱动光标飞行；点击时 UIA 走 Invoke、CDP 重新求值后派发 |
| 用户活动 | `ignore` / `pause`（冻结时间轴并补偿暂停时长）/ `cancel`，以及 `avoidUserCursor` 避让 |
| 取消 | Ctrl+C / Ctrl+Break → 退出码 130；`userActivity=cancel` 检测到真实输入也返回 130 |
| CLI | `validate` / `run` / `backends`；`--dry-run`、`--no-render`、`--backend`、`--speed`、`--scale`、`--opacity`、`--user-activity`、`--cdp-port`、`--no-trail`、`--snapshot` |
| 退出码 | 0 成功 / 2 脚本无效 / 3 执行失败 / 4 环境不满足 / 130 用户取消 |

## 取消与路径回归

取消（测试驱动 `tests/cancel-test.exe` 在独立进程组里启动 CLI）：

| 场景 | 结果 |
| --- | --- |
| Ctrl+Break（等价 Ctrl+C） | `exit=130`，输出“已取消。” |
| `userActivity=cancel` + 真实输入（SendInput 仅测试用） | `exit=130`，输出“已取消。” |
| `--cancel-after 800`（测试钩子） | `exit=130` |

路径回归（1200×800 靶窗口覆盖示例坐标，`--no-render`）：

| 示例 | 结果 |
| --- | --- |
| hello / drag-drop / scroll-page / double-click / easing-curves | exit 0 |
| slow-motion / custom-cursor / parallel / yield-to-user | exit 0 |
| multi-monitor（负坐标，无副屏） | exit 3，错误 `(-600, 300) 处没有可接收输入的窗口` |

边界快照（不崩溃，窗口按屏幕裁剪）：

| 坐标 | 快照尺寸 |
| --- | --- |
| (0, 0) | 73×76 |
| (3839, 2159) | 27×27 |
| (-600, 300) | 73×76（内容在屏幕外，仅窗口贴边） |

## 功能验证记录

- `samples/` 中的示例全部通过 `validate`；`invalid.json` 给出 4 条带路径的错误。
- `hello.json` 对 WinForms 靶窗口：75 条 move、down/up、57 条拖拽补帧、`wheel -360`；真实光标与前台窗口未改变。
- `double-click.json`：靶窗口收到 `dblclk-left`。
- `uia-name.json`：按 `name="点击我"` 定位到 (307,619)，Invoke 触发按钮（靶日志 `button-click 1`）。
- `cdp-button.json`：无头 Edge + 9222，`#go` 定位到 (290,279)，页面标题变为 `clicked 1`。

## 构建与运行

构建需要 MSVC（VS 2022 Build Tools）与 Windows SDK；脚本会自动生成内嵌的 SVG 与 Schema。

```powershell
pwsh build.ps1                     # 静态 CRT，产物 build\gsim-cpp.exe
pwsh build.ps1 -DynamicCrt         # 动态 CRT，用于体积对照

build\gsim-cpp.exe backends
build\gsim-cpp.exe validate samples\hello.json
build\gsim-cpp.exe run samples\hello.json
build\gsim-cpp.exe run samples\hello.json --scale 2 --opacity 0.55
build\gsim-cpp.exe run samples\hello.json --user-activity pause
build\gsim-cpp.exe run samples\browser-cdp.json --cdp-port 9222   # 需 Edge/Chrome 开调试端口
build\gsim-cpp.exe run samples\hello.json --snapshot frame.bmp
```

取消测试：

```powershell
cl /nologo /std:c++20 /O2 /MT /EHsc /utf-8 tests\cancel-test.cpp /Fe:tests\cancel-test.exe /link user32.lib
tests\cancel-test.exe "$PWD\build\gsim-cpp.exe" "$PWD\samples\still-demo.json" break
tests\cancel-test.exe "$PWD\build\gsim-cpp.exe" "$PWD\samples\cancel-policy.json" input
```

## 实现要点

- **ULW 的源 DC 尺寸必须与 psize 一致**：只改 `psize` 而源 DC 仍是旧尺寸时，
  `UpdateLayeredWindowIndirect` 会返回成功但完全不合成；现在窗口/DIB/psize 始终同尺寸。
- 每帧只渲染光标附近的场景包围盒（轨迹 + 波纹 + 光标，≤512×512），不铺整屏。
- D2D 渐变画刷与几何共用设计坐标系，跟随世界变换。
- 先 `Present` 再注入；只投递 `PostMessageW`，不调用 `SetCursorPos`/`SendInput`。
- Ctrl+C 用 `SetConsoleCtrlHandler` 置原子标志，执行循环在帧边界退出并返回 130。
- CDP 用系统 WinHTTP WebSocket；UIA 用原始 COM（`IUIAutomation`），不引第三方库。
- SVG 与 JSON Schema 都在构建时从 `assets/`、`schema/` 内嵌，保持单一来源。

## 已知限制

- `physical` 后端未实现（显式拒绝，不会移动真实光标）。
- 没有 `--log-json`；日志是中文控制台文本。
- 元素目标在播放前解析一次用于飞行；CDP 点击时会重新求值，UIA 触发时重新查找。
- 仅 Windows；负坐标/多屏按虚拟屏幕物理像素处理，但没有真实副屏回归；负坐标注入在没有副屏时按预期失败。
- 快照固定取时间轴中间帧。

## 目录

```
src/main.cpp       CLI、执行循环、用户活动、取消
src/script.*       强类型脚本模型、默认值、缓动、语义校验
src/schema.*       JSON Schema 子集校验
src/timeline.*     时间轴（动作/片段/波纹）
src/backends.*     wm / uia / cdp 后端与目标解析
src/render.*       Direct2D 外观、轨迹、波纹、快照
src/win32.*        分层窗口、DIB、注入、DPI
src/svg.h          SVG 路径子集
src/json.h         极简 JSON 解析
assets/            光标设计源（Mouse01.svg，构建时内嵌）
schema/            脚本 JSON Schema（构建时内嵌）
samples/           示例脚本
tests/             取消路径测试驱动
build.ps1          生成内嵌资源 + 调用 MSVC
```
