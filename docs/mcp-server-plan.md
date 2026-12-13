# GSimmouse MCP Server 设计文档（规划稿）

> 状态：规划稿，未实现。本文只描述设计与边界，不代表代码已经存在。
>
> 目标读者：实现者、维护者、MCP 客户端集成者。
>
> 关联文档：`docs/live-mode.md`、`schema/script.schema.json`、`README.md`。

## 1. 背景与目标

GSimmouse 目前通过 `gsim-cpp.exe` 提供脚本执行、虚拟指针渲染和实时模式（live）。实时模式已经具备“逐条发送动作、立即执行、串行排队”的能力，适合被 agent 驱动，但它不是标准 MCP 服务：agent 需要自己处理子进程、NDJSON 帧、错误码和截图。

本项目要新增一个**独立的 MCP 服务**，把 GSimmouse 的基础能力暴露给 AI Agent：

    MCP Client
        │  JSON-RPC over stdio
        ▼
    gsim-mcp.exe
        │  NDJSON over pipes
        ▼
    gsim-cpp.exe live

目标闭环：

    截图 → 定位 → 移动/点击/拖拽/滚动/按键 → 再截图验证

### 1.1 目标

- 标准 MCP stdio 服务，可被 Claude Desktop、Codex、Cursor 等客户端直接启动。
- 只暴露基础动作，不要求 agent 理解 GSimmouse 脚本格式。
- 保持虚拟指针语义：**不移动真实系统光标**。
- 工具参数强校验；失败可读、可恢复；进程不挂死。
- 人类可观察：默认渲染覆盖层，日志只走 stderr。
- 实现上不改变 `gsim-cpp` 的既有功能、命令行、退出码、脚本格式和 live 协议。

### 1.2 非目标

- 不暴露通用 `run_script` / `run_step`，避免 agent 直接执行任意脚本。
- 不暴露文件读写、进程管理、窗口枚举、注册表等系统工具。
- 不支持任意文本 `type_text`；v1 只支持物理键和组合键。
- 不支持多鼠标、自动鼠标组、蜂群、trace 路径、键显、profile 编辑。
- 不承诺操作 elevated/UIPI 窗口、全屏游戏、受保护内容。
- 不做 SSE/HTTP 传输；v1 只做 stdio。

## 2. 设计原则

1. **零侵入**：MCP 是新增的可选可执行文件；`gsim-cpp` 不依赖 MCP，单独构建、单独运行、行为不变。
2. **最小工具面**：只暴露 agent 完成桌面操作所需的动作，不把整个脚本能力搬进 MCP。
3. **协议优先**：错误分层、参数校验、取消/超时都在 MCP 层处理，不把原始 live 错误直接丢给模型。
4. **可观察**：覆盖层可见；stdout 只允许协议帧；日志可诊断但不泄露截图内容。
5. **可恢复**：子进程崩溃/挂起可重启；动作超时可取消；按键/按钮不残留。

## 3. 兼容性契约（硬约束）

本节是实现的硬约束。任何与本节冲突的设计都必须先修改本文并评审。

### 3.1 构建隔离

- 新增 CMake 选项 `GSIM_BUILD_MCP`，**v1 默认 OFF**。
- 默认执行 `pwsh build.ps1` 时，构建行为、产物和退出码与今天完全一致；只产出 `gsim-cpp.exe` 及现有资产。
- 需要 MCP 时显式开启：

      pwsh build.ps1 -WithMcp

  或：

      cmake -S . -B build -DGSIM_BUILD_MCP=ON
      cmake --build build --target gsim-mcp

- `gsim-cpp` target 不得依赖 `gsim-mcp`，也不得链接 MCP 的任何目标。
- 即使 `GSIM_BUILD_MCP=ON`，单独构建 `gsim-cpp` 也必须成功：

      cmake --build build --target gsim-cpp

- MCP 的 CMake 代码必须放在 `if(GSIM_BUILD_MCP)` 保护块内；关闭时不得影响配置、编译或安装规则。
- MCP 不链接 `gsimmouse-core`，避免把 MCP 的依赖和编译选项带进 `gsim-cpp`。MCP 只复用 header-only 的 `src/json.h`；Win32 小工具在 MCP 内实现。
- 不新增 `gsim-cpp` 的运行时依赖、DLL、配置文件或资产。

### 3.2 运行隔离

- `gsim-cpp.exe` 可以单独复制、单独运行；不要求 `gsim-mcp.exe` 存在。
- `gsim-mcp.exe` 通过子进程启动 `gsim-cpp.exe live`，不注入 DLL、不做 API hook、不修改全局环境变量、不写注册表、不安装服务/开机启动。
- MCP 使用自己的 Job Object 只管理自己的子进程；不得终止用户手动启动的其他 `gsim-cpp` 进程。
- MCP 不创建全局互斥量，不阻止 `gsim-cpp` 独立运行；反过来，`gsim-cpp` 也不感知 MCP。
- MCP 运行时不写入仓库目录、`build/` 或 `gsim-cpp` 所在目录；日志写 stderr，截图不落盘。
- MCP 子进程的 stdout/stderr 都是管道；`gsim-cpp live` 必须能在“stdin/stdout 均被重定向”的情况下正常工作。这是现有 live 的设计用途，但实现时必须做集成测试。
- MCP 崩溃或被关闭时，Job Object 只清理它自己的子进程；独立运行的 `gsim-cpp` 不受影响。
- `gsim-cpp` 崩溃时，MCP 返回 `backend_unavailable` 并在下一次调用时重启；其他 `gsim-cpp` 实例不受影响。

### 3.3 协议与格式隔离

- 不修改 `schema/script.schema.json`。
- 不修改 `samples/` 中现有文件。
- 不修改 `docs/live-mode.md` 的既有协议语义。
- 不修改 `live.cpp`、`backends.cpp`、`render.cpp`、`script.cpp`、`main.cpp` 等 `gsim-cpp` 源文件。
- v1 不新增 live 操作码；MCP 只使用现有的 `command`、`probe`、`ping`、`sync`、`status`、`cancel`、`shutdown`。
- 截图由 MCP 自己用 Win32/WIC 完成，不要求 live 增加 `snapshot`。
- 如果未来确实需要扩展 live（例如 `snapshot` 或 `release`），必须是**新增、可选、向后兼容**的操作；不得改变现有帧字段、默认值、错误码或退出码；必须单独评审并保留旧客户端可用性。

### 3.4 失败隔离

- MCP 配置错误、MCP 崩溃、MCP 找不到 `gsim-cpp.exe`，都只影响 MCP 自己；`gsim-cpp` 仍可独立运行。
- `gsim-cpp` 的退出码 0/2/3/4/130 保持不变；MCP 不重新定义这些退出码。
- MCP 不把 live 的协议错误变成进程崩溃；协议错误应返回 JSON-RPC 错误，工具失败应返回 `isError` 结果。
- MCP 不因为单个工具失败而退出；只有 stdin EOF 或不可恢复的启动错误才退出。

### 3.5 禁止事项

- 禁止把 MCP 代码写进 `gsim-cpp` 的 `main.cpp`。
- 禁止让 `gsim-cpp` 启动 MCP。
- 禁止把 `gsim-mcp.exe` 设为 `gsim-cpp` 的必需依赖。
- 禁止在 MCP 中传 `--allow-physical`，也禁止提供任何开启 physical 的开关。
- 禁止 MCP 修改 `defaults.json`、脚本、Schema 或生成物。
- 禁止 MCP 在 stdout 打印日志、调试信息或子进程原始输出。

### 3.6 回归验收

默认构建（不含 MCP）必须通过：

    pwsh build.ps1
    build/gsim-cpp.exe validate samples/hello.json
    build/gsim-cpp.exe backends
    build/gsim-cpp.exe live --backend wm --no-render < samples/live-demo.ndjson
    tests/cancel-test.exe

检查点：

- `validate samples/hello.json` 退出码 0。
- `backends` 输出与当前版本一致。
- live 自检输出 `ready` 并以 `closed` 收尾，退出码 0；显式 `--backend wm` 是预期用法。
- `cancel-test.exe` 通过。
- 无效脚本仍返回退出码 2；环境不满足仍返回 4；取消仍返回 130。
- `gsim-cpp.exe` 单独复制到其他目录后仍可运行（不依赖 MCP 文件）。

MCP 构建必须通过：

    pwsh build.ps1 -WithMcp
    build/gsim-mcp.exe --help

并额外跑第 10 节的 MCP 测试。

## 4. 总体架构

    MCP Client (Claude Desktop / Codex / Cursor / ...)
            │  JSON-RPC 2.0 over stdio，一行一条
            ▼
      gsim-mcp.exe
       ├─ protocol    initialize / tools/list / tools/call / ping / cancelled
       ├─ tools       9 个高层工具、参数校验、结果 JSON
       ├─ bridge      CreateProcess + 管道，ready/ack/status/cancel/shutdown
       ├─ screenshot  GDI BitBlt + WIC PNG + base64
       └─ lifecycle   lazy start、超时、重启、Job Object 清理
            │  NDJSON over stdin/stdout
            ▼
      gsim-cpp.exe live --backend wm [--no-render]
       └─ 现有 Script / Backend / Render：虚拟指针、wm/uia/cdp、覆盖层

### 4.1 为什么用子进程桥接

| 方案 | 优点 | 缺点 | 结论 |
| --- | --- | --- | --- |
| 子进程桥接 | 复用现有 live；进程隔离；不改核心；取消/关闭语义现成 | 多一层管道；需处理生命周期；MCP 复制一份 command JSON 契约 | **v1 采用** |
| 进程内 LiveEngine | 单进程；可直接拿渲染器快照；部署简单 | 需要重构私有 `LiveSession`、线程和输出；回归风险高 | P3 再评估 |
| 在 `gsim-cpp` 内加 MCP 模式 | 单进程 | 把 MCP 依赖带进主程序，违反零侵入 | 不采用 |

桥接的关键理由：`LiveSession` 目前在 `live.cpp` 的匿名命名空间内，stdout 直接写协议帧；要在进程内复用，必须重构一个正在稳定工作的状态机。v1 不值得为此承担回归风险。MCP 侧定义 `EngineClient` 接口，未来可替换为进程内实现。

### 4.2 进程与线程模型

- MCP 主线程：读 stdin、解析 JSON-RPC、串行处理请求。
- 同一时刻只允许一个工具在执行；MCP 内部用互斥量保证。
- 子进程 stdout 由 MCP 同步按行读取；读到 `ack` 即返回。
- 子进程 stderr 由一个轻量读取循环持续排空，写入 MCP stderr；防止管道写满导致子进程阻塞。
- v1 不做并发工具调用；长动作靠时长上限约束。P2 再引入 worker + `notifications/cancelled`。

## 5. MCP 协议层

### 5.1 传输与帧

- stdio，二进制模式，UTF-8。
- 每条消息一行 JSON，以 LF 分隔；不使用 `Content-Length`。
- stdout 只允许 JSON-RPC 帧；日志、子进程 stderr 一律走 MCP stderr。
- 请求行上限 4 MiB；超限返回 `-32600`，不崩溃。
- 不支持 JSON-RPC batch；收到数组按 `-32600` 处理。
- 响应写完立即 flush。

### 5.2 版本协商

| 版本 | v1 策略 |
| --- | --- |
| 2025-11-25 | 主版本；initialize / initialized / tools / ping / cancelled |
| 2025-06-18 | 兼容协商，回显该版本；v1 使用的工具能力足够 |
| 2026-07-28 | P2 双栈；v1 不声明支持 |
| 更老版本 | 统一回 2025-11-25，由客户端决定是否继续 |

`initialize` 返回：

    {
      "protocolVersion": "2025-11-25",
      "capabilities": { "tools": { "listChanged": false } },
      "serverInfo": { "name": "gsim-mcp", "version": "0.1.0" },
      "instructions": "Virtual pointer only. Coordinates are physical pixels of the virtual screen, origin at the primary monitor top-left. Take a screenshot before acting. The real system cursor is never moved."
    }

`instructions` 用于把坐标约定、截图优先和安全边界直接告诉模型，避免在每个工具描述里重复。

### 5.3 请求与响应

- `tools/list`：返回 9 个工具，顺序固定，不分页。
- `tools/call`：校验 `name` 与 `arguments`；执行成功返回 `content` 文本块；截图额外返回 `image` 块。
- `ping`：返回空结果。
- `notifications/initialized`：忽略。
- `notifications/cancelled`：P2 处理；v1 记录并尽快在下一个检查点返回取消。
- 不声明 resources/prompts/sampling/roots；不发送 `notifications/tools/list_changed`。

### 5.4 错误分层

协议层错误用 JSON-RPC error：

| code | 场景 |
| --- | --- |
| -32700 | JSON 解析失败 |
| -32600 | 非法请求、batch、超大帧 |
| -32601 | 未知方法 |
| -32602 | 未知工具、参数 schema 不合法 |
| -32603 | MCP 内部错误 |
| -32800 | 请求被取消（P2） |

工具执行失败用 `result.isError: true`，内容为文本 JSON。这样模型能看到错误并重试，而不是把可恢复错误当成协议崩溃。

## 6. 工具设计

### 6.1 通用约定

- 坐标：整数，虚拟屏幕**物理像素**；原点为主显示器左上角；多显示器时可为负；范围 ±100000。
- 时长：毫秒；动作类 v1 上限 10s；`wait` 上限 30s。
- 工具名统一 `gsim_` 前缀，降低与其他桌面 MCP 的冲突。
- 工具描述用英文；文档和错误提示用简体中文。
- 每个工具 `inputSchema.additionalProperties = false`；跨字段约束由服务端校验。
- 动作类工具返回值都包含 `ok`、`cursor`、`screen`、`elapsed_ms`、`backend`。
- 动作类注解：`readOnlyHint=false`、`destructiveHint=true`、`idempotentHint=false`、`openWorldHint=false`。
- `gsim_screenshot` / `gsim_status`：`readOnlyHint=true`、`destructiveHint=false`、`idempotentHint=true`。

### 6.2 工具清单

| 工具 | 作用 | 关键参数 | 返回 |
| --- | --- | --- | --- |
| `gsim_mouse_move` | 移动虚拟指针 | `x`, `y`, `duration_ms?` | 光标、屏幕、耗时 |
| `gsim_mouse_click` | 点击当前或指定坐标 | `x?`, `y?`, `button?`, `count?`, `hold_ms?` | 光标、屏幕、耗时 |
| `gsim_mouse_drag` | 从起点拖到终点 | `to_x`, `to_y`, `from_x?`, `from_y?`, `button?`, `duration_ms?` | 光标、屏幕、耗时 |
| `gsim_mouse_scroll` | 在当前或指定坐标滚动 | `dx?`, `dy?`, `x?`, `y?` | 光标、屏幕、耗时 |
| `gsim_key_press` | 按键或组合键 | `key`, `modifiers?`, `hold_ms?` | 光标、屏幕、耗时 |
| `gsim_wait` | 等待 UI 稳定 | `ms` | `waited_ms` |
| `gsim_screenshot` | 抓合成桌面 | `max_width?` | PNG 图片 + 尺寸/scale/屏幕 |
| `gsim_status` | 查询会话与指针状态 | 无 | running/backend/screen/cursor/held/pending/pid |
| `gsim_release_all` | 释放卡住的按钮/按键 | 无 | 释放后的状态 |

### 6.3 参数细节

#### gsim_mouse_move

| 字段 | 类型 | 必填 | 范围/默认 | 说明 |
| --- | --- | --- | --- | --- |
| `x` | integer | 是 | ±100000 | 虚拟屏幕物理像素 |
| `y` | integer | 是 | ±100000 | 同上 |
| `duration_ms` | integer | 否 | 0..10000，默认 400 | 移动动画时长；0 表示瞬移 |

行为：发送 live `move` step；`await=input`，等输入与动画都完成。

#### gsim_mouse_click

| 字段 | 类型 | 必填 | 范围/默认 | 说明 |
| --- | --- | --- | --- | --- |
| `x` | integer | 否 | ±100000 | 与 `y` 同时给或都不给 |
| `y` | integer | 否 | ±100000 | 同上 |
| `button` | string | 否 | left/right/middle，默认 left | 按钮 |
| `count` | integer | 否 | 1..3，默认 1 | 2 表示双击 |
| `hold_ms` | integer | 否 | 10..2000 | 单次按下时长；省略用核心默认 |

行为：

- 给 `x`/`y`：先发 `move`（`duration=0`）到目标，再发 `click`；两条命令串行。
- 不给：直接在当前指针位置发 `click`。
- 只给一个：参数错误。
- `click` 的 live step 本身**不带 x/y**，它只点击当前光标位置；这是本工具需要两次命令的原因。

#### gsim_mouse_drag

| 字段 | 类型 | 必填 | 范围/默认 | 说明 |
| --- | --- | --- | --- | --- |
| `to_x` | integer | 是 | ±100000 | 终点 |
| `to_y` | integer | 是 | ±100000 | 终点 |
| `from_x` | integer | 否 | ±100000 | 与 `from_y` 同时给或都不给；省略用当前指针 |
| `from_y` | integer | 否 | ±100000 | 同上 |
| `button` | string | 否 | left/right/middle，默认 left | 拖拽按钮 |
| `duration_ms` | integer | 否 | 0..10000，默认 600 | 按住后移动时长 |

行为：发送 live `drag` step；`from` 省略时由 live 使用当前光标；结束后自动抬起。

#### gsim_mouse_scroll

| 字段 | 类型 | 必填 | 范围/默认 | 说明 |
| --- | --- | --- | --- | --- |
| `dx` | integer | 否 | -100..100 | 水平格数，正数向右 |
| `dy` | integer | 否 | -100..100 | 垂直格数，正数向上 |
| `x` | integer | 否 | ±100000 | 与 `y` 同时给或都不给；先移动再滚 |
| `y` | integer | 否 | ±100000 | 同上 |

约束：`dx`/`dy` 至少给一个。给 `x`/`y` 时先发 `move`（`duration=0`），再发 `scroll`；不给则直接在当前指针处滚动。`scroll` 的 live step 本身不带坐标。

#### gsim_key_press

| 字段 | 类型 | 必填 | 范围/默认 | 说明 |
| --- | --- | --- | --- | --- |
| `key` | string | 是 | 1..32 字符 | 物理键名或别名，如 `KeyA`、`Enter`、`A`、`Esc` |
| `modifiers` | string[] | 否 | ctrl/shift/alt/win | 修饰键，去重 |
| `hold_ms` | integer | 否 | 10..2000 | 主键按住时长；省略用核心默认 |

行为：

- 无修饰键：发一条 `keyPress` step。
- 有修饰键：按 ctrl→shift→alt→win 顺序发 `keyDown`，再发 `keyPress` 主键，最后逆序发 `keyUp`。
- 任一步失败：`finally` 中补发已按下修饰键的 `keyUp`；若补发失败，尝试 `gsim_release_all` 或重启。
- `key` 本身是修饰键时，不再重复按下。

#### gsim_wait

| 字段 | 类型 | 必填 | 范围/默认 | 说明 |
| --- | --- | --- | --- | --- |
| `ms` | integer | 是 | 0..30000 | 等待毫秒数 |

行为：发送 live `wait` step；注意 live 的 `wait` 受 `--speed` 缩放，MCP 默认 `speed=1`。

#### gsim_screenshot

| 字段 | 类型 | 必填 | 范围/默认 | 说明 |
| --- | --- | --- | --- | --- |
| `max_width` | integer | 否 | 320..7680 | 输出最大宽度；超限等比缩小 |

返回：

- 一个 `text` content block：`ok`、`width`、`height`、`scale`、`screen`、`bytes`、`running`。
- 一个 `image` content block：`mimeType=image/png`，`data` 为 base64。

行为：

- 不需要 live 子进程；未启动时抓当前桌面，`running=false`。
- 启动时抓合成桌面，覆盖层如果可被捕获则包含指针。
- 先 `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)`，再按虚拟屏幕物理像素抓取。
- 输出坐标映射：`screen.x + image_x / scale`，`screen.y + image_y / scale`。
- 不写磁盘；不记录像素内容。
- 若 base64 后超过 8 MiB（默认上限，可配置），按 0.75 逐级缩小并更新 `scale`，直到满足上限。

#### gsim_status

无参数。返回：

    {
      "ok": true,
      "running": true,
      "pid": 20012,
      "backend": "wm",
      "render": true,
      "screen": { "x": 0, "y": 0, "width": 3840, "height": 2160 },
      "cursor": { "x": 1339, "y": 1534 },
      "held": { "buttons": [], "keys": [] },
      "active": false,
      "pending": 0,
      "capabilities": { "target": false, "targetCache": true, "keyboard": true }
    }

未启动时 `running=false`，仍返回 Win32 计算出的 `screen`；不主动启动子进程。

#### gsim_release_all

无参数。行为：

1. 查询 live `status` 的 `held`。
2. 对每个按下的按钮发 `up`，对每个按下的键发 `keyUp`。
3. `NotHeld` 视为已释放，继续处理其他项。
4. 若释放命令失败或子进程无响应：尝试优雅 `shutdown`，再重启；返回重启后的状态。

### 6.4 返回示例

动作成功：

    {
      "ok": true,
      "tool": "gsim_mouse_click",
      "cursor": { "x": 640, "y": 360 },
      "screen": { "x": -1920, "y": 0, "width": 3840, "height": 1080 },
      "elapsed_ms": 118,
      "backend": "wm"
    }

动作失败：

    {
      "ok": false,
      "error": {
        "code": "target_timeout",
        "message": "目标窗口在 3000ms 内未就绪",
        "hint": "确认窗口未最小化；v1 只支持坐标点击",
        "retryable": true
      }
    }

`isError=true`，文本块内容为上述 JSON。

## 7. live 桥接层

### 7.1 启动

- 路径解析顺序：`gsim-mcp.exe` 同目录的 `gsim-cpp.exe` → 环境变量 `GSIM_CPP_PATH` → `PATH`。
- 命令行：

      gsim-cpp.exe live --backend wm --live-idle-timeout 0 [--no-render] [--scale ...] [--opacity ...]

- `--backend` 必须显式传入，默认 `wm`；不使用 `auto`，避免无锚定目标时按设计拒绝。
- `--live-idle-timeout 0` 表示永不因空闲退出；由 MCP 控制生命周期。
- 使用 `CreateProcessW` + 匿名管道；`STARTF_USESTDHANDLES`；`CREATE_NO_WINDOW` 避免控制台闪窗。
- 子进程加入 Job Object，设置 `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`。
- 等待 `ready`，超时 5s；校验 `protocol`、`backend`、`screen`、`capabilities`。
- 启动失败时捕获 stderr 尾部，返回 `backend_unavailable`，附退出码和错误摘要。

### 7.2 命令与应答

- MCP 生成单调递增整数 `id`。
- 每条命令一个 live `command`，`await` 使用默认 `input`（输入注入与视觉动画都完成），保证工具返回时动作已生效。
- 读取子进程 stdout，直到 `type=ack` 且 `id` 匹配；`event commandStarted` 忽略但可用于更新 `pending`。
- `ack.ok=false` 时按第 7.4 节映射错误。
- `ack.cursor` / `ack.held` 直接用于工具返回，不再额外 `probe`。
- 未启动时 `gsim_status` / `gsim_screenshot` 不启动子进程；第一次动作工具调用才 lazy start。

### 7.3 status / cancel / shutdown

- `status`：读取当前状态；MCP 串行处理，所以正常情况下 `pending=0`。
- `cancel`：超时或客户端取消时发送；live 会取消当前命令和排队命令，各回 `Cancelled` ack；会话继续。
- `shutdown`：正常关闭；等 `closed` 最多 2s；超时发 `shutdown force`；再超时 `TerminateJobObject`。
- stdin EOF：先 `shutdown`，再清理 Job Object；MCP 退出码 0。

### 7.4 错误映射

| live 错误 | MCP code | retryable | 说明 |
| --- | --- | --- | --- |
| `InvalidJson` / `InvalidScript` | `invalid_argument` | false | MCP 构造的帧不应出现；出现即实现 bug 或参数越界 |
| `FrameTooLarge` | `invalid_argument` | false | live 单行上限 1 MB；MCP 应保证帧小于该值 |
| `QueueFull` | `busy` | true | 正常串行下不应出现 |
| `AlreadyHeld` / `NotHeld` | `state_conflict` | false | 释放逻辑或组合键失败 |
| `TargetUnavailable` | `target_not_found` | true | v1 无 target 工具，保留映射 |
| `TargetTimeout` | `target_timeout` | true | 同上 |
| `Unsupported` | `unsupported` | false | 后端不支持 |
| `Backend` | `backend_error` | true | 输入注入失败、窗口拒绝 |
| `Cancelled` | `cancelled` | true | 被取消 |
| `ShuttingDown` | `not_ready` | true | 正在关闭 |
| 子进程退出/管道断开 | `backend_unavailable` | true | 附 stderr 尾部与退出码 |
| MCP 侧超时 | `timeout` | true | 已尝试 cancel/kill |
| 其他 | `internal` | false | 记录诊断 |

### 7.5 超时与重启

- 每条动作超时 = 动作时长 + 5s；默认 15s；硬上限 30s。
- `gsim_screenshot` 超时 10s；`gsim_status` 2s；`gsim_release_all` 3s。
- 超时处理：`cancel` → 等 1s ack → `shutdown force` → 等 1s → `TerminateJobObject`。
- 子进程死亡后，下一次动作调用重启；60s 内最多重启 3 次；超过返回 `backend_unavailable` 并进入冷却。
- 任何路径都不得让 MCP 主线程永久阻塞。

## 8. 安全与运维

- **不移动真实光标**：后端 `physicalAllowed=false`；MCP 不提供 physical 开关；集成测试断言动作前后 `GetCursorPos()` 不变。
- **破坏性操作**：点击、拖拽、滚动、按键都标注 `destructiveHint=true`；文档要求客户端保留人工确认/拒绝能力。
- **截图隐私**：截图可能包含敏感桌面内容；默认不落盘、不写日志、不上传。
- **提权窗口**：UIPI/elevated 窗口可能拒绝 `wm` 注入；返回 `backend_error`，不尝试提权。
- **用户活动**：live 固定 `userActivity=ignore`，真人操作不会自动中止 agent；建议动作短、串行、有人监督。
- **日志**：只记录工具名、耗时、错误码、子进程退出码；不记录像素、不记录完整命令参数中的敏感文本。
- **单会话**：一个 MCP server 对应一个 live 子进程；不建议多个 agent 同时操作同一桌面。P2 可加会话名/互斥。
- **不持久化**：不写注册表、不装服务、不创建开机启动项、不修改 `defaults.json`。

## 9. 代码组织与构建

建议新增 `src/mcp/`，与现有 `src/` 平铺代码隔离：

    src/mcp/
      main.cpp              CLI、stdio 主循环、EOF/退出
      config.h/.cpp         参数、路径解析、默认值
      json_writer.h/.cpp    序列化、转义、base64
      json_rpc.h/.cpp       帧解析、ID 保真、响应/错误构造
      server.h/.cpp         initialize / tools/list / tools/call / ping
      tools.h/.cpp          9 个工具、schema、参数校验、结果组装
      engine_client.h/.cpp  CreateProcess、管道、ready/ack、超时、重启
      screenshot.h/.cpp     BitBlt + WIC PNG + 缩放
      win32_util.h/.cpp     DPI、虚拟屏幕、进程/管道小工具

构建：

- `CMakeLists.txt` 增加 `option(GSIM_BUILD_MCP "Build gsim-mcp" OFF)` 和受保护的 `add_executable(gsim-mcp ...)`。
- `gsim-mcp` 只链接 `user32 gdi32 ole32 oleaut32 windowscodecs` 等 Win32/WIC 库；不链接 `gsimmouse-core`。
- 只 include `src/json.h`（header-only），不复制或修改它。
- `build.ps1` 增加 `-WithMcp` 开关；默认分支不变。
- 新增 install 规则，但只在 `GSIM_BUILD_MCP=ON` 时生效。
- 不引入第三方 JSON 库；JSON writer 与 base64 自己实现。

JSON 层注意：

- `gjson::Value` 的数字是 `double`；MCP 请求的 `id` 不能依赖它保真。
- `json_rpc` 层应对顶层 `id` 做原始 token 扫描，保留整数/字符串原样；其他字段用 `gjson`。
- live 命令的 `id` 由 MCP 生成小整数，不存在精度问题。

## 10. 测试计划

### 10.1 单元测试

- JSON-RPC 帧：半行、多行、空行、超大行、非法 JSON、batch 数组、ID 数字/字符串保真。
- 版本协商：2025-11-25、2025-06-18、未知版本、缺失 initialize。
- tools/list：9 个、顺序稳定、schema 合法、`additionalProperties=false`。
- 参数校验：缺参、越界、x/y 只给一个、scroll 无 delta、未知字段。
- 错误映射：每个 live code → MCP code；`isError` 与 JSON-RPC error 分层。
- JSON writer：转义、负数、大整数、UTF-8、base64。

### 10.2 桥接测试（fake live）

写一个 `tests/fake-live.cpp`，按 NDJSON 输出 `ready/ack/status/closed`：

- 正常 command/ack 往返；事件穿插；id 匹配。
- 子进程不返回 ack → 超时 → cancel → kill → 重启。
- 子进程启动即退出 → `backend_unavailable`，stderr 尾部可见。
- stdout 出现非 JSON 日志 → 明确报错，不静默吞掉。
- 超长帧、半行、进程被杀。

### 10.3 集成测试（真实桌面）

- 启动 `gsim-mcp.exe`，initialize → tools/list → status → move 到屏幕角落 → screenshot → click 测试窗口 → key_press → release_all → EOF。
- 断言：每个响应都是合法 JSON-RPC；stdout 无多余文本；截图 PNG 可解码；**真实光标位置全程不变**。
- 多显示器/负坐标：在副屏坐标 move/click，截图 `screen` 一致。
- 覆盖层捕获：P0 spike 验证 BitBlt + `CAPTUREBLT` 能否抓到 D2D/DirectComposition 覆盖层；抓不到则降级为“截图不含指针，位置由 status 提供”，或 P2 评估 live snapshot。
- 高 DPI：150%/200% 缩放下坐标与截图尺寸一致（物理像素）。
- 取消（P2）：`notifications/cancelled` 中断 10s move，无卡键/卡按钮。

### 10.4 回归测试

- 默认 `GSIM_BUILD_MCP=OFF` 下跑第 3.6 节全部命令。
- `GSIM_BUILD_MCP=ON` 下单独构建 `gsim-cpp` 并跑同样命令。
- 对比 `gsim-cpp.exe` 的 `--help`、`backends`、`validate` 输出与退出码；不要求字节级一致，但语义必须一致。
- 确认 `gsim-cpp.exe` 单独复制到无 MCP 的目录仍可运行。

## 11. 分阶段实施

| 阶段 | 内容 | 产出 |
| --- | --- | --- |
| P0 验证/骨架 | CMake option、MCP 空壳、JSON writer、JSON-RPC 帧、initialize/tools/list、fake live、截图可行性 spike、live 协议核对 | 可连上的空壳 + 风险结论 |
| P1 MVP | engine client、动作工具、status/release_all、错误映射、真实光标不变测试 | “截图→点击→按键”闭环 |
| P2 可用性 | 截图工具与降采样、cancelled、UIA target（若确认语义）、2026-07-28 双栈、structuredContent/outputSchema、dry-run | 更稳的视觉闭环与协议兼容 |
| P3 加固/交付 | 真实窗口集成测试、崩溃/超时/多显示器/DPI、文档、配置示例、打包、签名 | 可分发版本 |

粗略工作量：P0 1–2 天，P1 3–5 天，P2 2–4 天，P3 2–3 天；一人约 2–3 周，不含签名/杀软误报沟通。

## 12. 风险

| 风险 | 影响 | 缓解 |
| --- | --- | --- |
| `LiveSession` 私有、stdout 直写 | 进程内复用需重构 | v1 桥接；MCP 定义 `EngineClient` 接口，P3 再换 |
| live ack 关联/命令形态 | 桥接层可能返工 | 已确认 ack 带 id、command 单 step；按“单条在途 + 串行”实现 |
| 截图抓不到 D2D/DirectComposition 覆盖层 | agent 看不到指针 | P0 spike；降级为不含指针的桌面截图 + status.cursor；P2 评估 live snapshot |
| 截图包含敏感信息 | 隐私 | 不落盘、文档提示、人工确认；不做自动上传 |
| UIPI/elevated 窗口 | wm 注入失败 | 返回 `backend_error`；文档明确不支持；不尝试提权 |
| live 固定 userActivity=ignore | 真人操作与 agent 冲突 | 动作短、串行、人工监督；P2 评估 user-activity 守卫 |
| 键盘布局/IME | 按键语义偏差 | 只暴露物理键名；不承诺文本输入 |
| 多显示器/DPI | 坐标错位 | 全链路物理像素；status.screen；高 DPI 测试 |
| 子进程僵尸/卡死 | MCP 挂起 | Job Object、超时 kill、stderr 排空、重启冷却 |
| 协议版本演进 | 新客户端连不上 | 先 2025-11-25；P2 双栈 2026-07-28 |
| 多个 agent 同时操作 | 指针/按键互相干扰 | 一个 MCP server 一个 live；文档禁止并行；P2 可选互斥 |
| 破坏性点击 | 误删/误操作 | annotations、人工确认、release_all、P2 dry-run |

## 13. 待决策项

| # | 决策 | 建议默认 |
| --- | --- | --- |
| 1 | v1 架构：子进程桥接 vs 进程内 LiveEngine | 桥接；MCP 内部留 `EngineClient` 接口 |
| 2 | MCP 是否默认构建 | `GSIM_BUILD_MCP=OFF`，显式 `-WithMcp`；保证默认构建零变化 |
| 3 | 截图是否进 v1 | 进；MCP 自己 BitBlt + WIC，不改 live 协议 |
| 4 | 工具面 9 个 vs 更小/更大 | 9 个；UIA target 放 P2 |
| 5 | 协议版本 | 先 2025-11-25 单栈；P2 双栈 |
| 6 | 键盘 | 只 `key_press`；不做 `type_text` |
| 7 | 后端 | 默认 `wm`；启动参数切换；per-call backend 放 P2 |
| 8 | 工具命名/描述语言 | `gsim_` 前缀；英文描述 + 中文文档 |
| 9 | 安全/运维 | 动作上限 10s；禁止 physical；P2 dry-run；发布前签名 |
| 10 | 单实例 | v1 不做全局互斥；文档禁止多 agent 并行；P2 评估 |
