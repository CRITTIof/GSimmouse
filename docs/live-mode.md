# 实时模式（live）

`run` 执行的是事先写好的整份脚本；实时模式让调用方（通常是 agent）**逐条发送动作并立即执行**，适合"下一步做什么取决于上一步结果"或"操作时机不确定"的场景。

```powershell
build\gsim-cpp.exe live --backend wm
```

进入实时模式后：

- **stdin** 每行一个 JSON 帧（NDJSON）。一行一个命令，可以随手发。
- **stdout** 每行一个 JSON 事件（NDJSON，纯 LF）。程序只往 stdout 写协议帧，人类可读日志走 stderr。
- 帧之间**严格串行排队执行**：同一时刻只有一条命令在跑，后到的命令顺延，不会重叠、不会丢。

`samples/live-demo.ndjson` 是一个不含输入注入的最小示例（`ping` + `wait` + `status` + `shutdown`），可直接 `build\gsim-cpp.exe live --no-render < samples\live-demo.ndjson` 自检。

一条命令的 `step` 与脚本 `steps[]` 里的写法**完全一致**（同一份 Schema、同一套默认值、同一套语义），所以已有的脚本动作可以直接抄进实时模式。

## 命令与选项

```
gsim-cpp.exe live [--backend wm|uia|cdp|auto] [--no-render] [--speed ...] [--scale ...]
                  [--opacity ...] [--cdp-port ...] [--no-trail] [--no-halo]
                  [--no-automation-notice] [--live-idle-timeout <毫秒>]
                  [--live-target-wait <毫秒>] [--live-target-timeout <毫秒>]
                  [--live-no-target-cache]
```

| 选项 | 默认 | 说明 |
| --- | --- | --- |
| `--live-idle-timeout` | `0` | 多久没有收到任何帧就自动退出（`0` 表示永不超时）。超时以 `closed.reason="idleTimeout"` 收尾，退出码 0 |
| `--live-target-wait` | `500` | 查找元素目标的最长等待（毫秒，范围 100–30000）。cdp 后端按 100ms 轮询；uia 后端单次查询不轮询 |
| `--live-target-timeout` | `2000` | 单条命令解析目标的耗时阈值（毫秒）。超过即判定 `TargetTimeout` 并**丢弃该次解析结果**，不写入缓存 |
| `--live-no-target-cache` | 关 | 关闭目标缓存，每次都重新定位 |

`run` 的视觉与后端选项（`--backend`、`--speed`、`--scale`、`--opacity`、`--cdp-port`、`--no-trail`、`--no-halo`、`--no-automation-notice`、`--no-render`）在 `live` 下含义相同。渲染、键盘覆盖层、自动化提示层的默认值取自 `defaults.json`，与批量模式共享。

实时模式**固定使用 `ignore` 用户活动策略**：用户的真实鼠标/键盘操作不会让命令暂停，也不会让命令取消（与 `run` 的 `pause`/`cancel` 不同；`--user-activity` 在此模式下被忽略并提示）。

## 请求帧

所有帧都是 JSON 对象，`op` 决定类型。可选的 `id` 会被原样回显，用于把应答与请求对上；`id` 支持整数或字符串。

### command：执行一步

```json
{"id":1,"op":"command","step":{"action":"move","x":420,"y":300,"duration":600}}
{"id":2,"op":"command","step":{"action":"click","target":{"by":"automationId","value":"submit"},"window":"登录"}}
{"id":3,"op":"command","step":{"action":"keyPress","key":"ENTER"}}
{"id":4,"op":"command","step":{"action":"wait","ms":300}}
```

字段：

| 字段 | 必填 | 说明 |
| --- | --- | --- |
| `step` | 是 | 与脚本 `steps[]` 元素完全相同的对象（`action` + 各自字段 + 可选 `label`） |
| `after` | 否 | 在**上一条命令视觉结束**后等多少毫秒再开始（默认 0，即紧接着执行） |
| `at` | 否 | 会话开始后的绝对毫秒时刻。`after` 与 `at` 只能给一个；都不给表示"排队后立即执行" |
| `now` | 否 | `true` 表示忽略排队、立即抢到当前时刻执行（仅在有把握当前没有命令在跑时使用） |
| `await` | 否 | `input`（默认）/`visual`/`none`，决定 ack 何时发出，见下文 |

`op` 也可以写成 `"cmd"`；`step` 也可以写成 `"cmd"`。推荐用 `"command"` + `"step"`。

### probe：只定位元素，不执行

```json
{"id":5,"op":"probe","target":{"by":"name","value":"关闭"}}
```

返回元素中心坐标和耗时，不点击、不滚动、不写缓存。适合"先看看目标在哪，再决定下一步"。

### ping / sync / status / cancel / shutdown

```json
{"id":6,"op":"ping"}
{"id":7,"op":"sync"}
{"id":8,"op":"status"}
{"id":9,"op":"cancel"}
{"id":10,"op":"shutdown"}
{"id":11,"op":"shutdown","force":true}
```

- `ping`：立即回 `pong`，用来测活。
- `sync`：先排空已到达的输入，再回一条 `ack` 加当前状态快照。
- `status`：只回状态快照，不排队。
- `cancel`：取消正在执行的命令和所有排队命令（各回一条 `Cancelled` 的 ack），**会话继续**。
- `shutdown`：优雅退出。已收到的命令继续执行完，然后 `closed`；`force:true` 则立即取消并退出。

## 应答帧

### ready

会话建立后第一条输出，包含后端、屏幕、当前指针位置和能力：

```json
{"type":"ready","protocol":1,"pid":20012,"backend":"wm","render":true,
 "screen":{"x":0,"y":0,"width":3840,"height":2160},"cursor":{"x":1339,"y":1534},
 "capabilities":{"target":false,"targetCache":true,"keyboard":true},
 "options":{"speed":1,"userActivity":"ignore","idleTimeoutMs":0,"targetWaitMs":500,"targetTimeoutMs":2000}}
```

`capabilities.target` 表示当前后端是否支持元素目标（`wm` 不支持）。客户端应当先读 `ready`，再发送命令。

### ack：请求回执

成功（默认在命令**视觉结束**时发出）：

```json
{"type":"ack","id":1,"ok":true,"action":"move","startedAt":0.551,"scheduledAt":0.551,
 "lateMs":0,"visualEndAt":600.551,"queueDepth":0,
 "cursor":{"x":420,"y":300},"held":{"buttons":[],"keys":[]}}
```

失败（时长为零的命令在启动时即可判失败；会跑的失败在对应时刻判失败）：

```json
{"type":"ack","id":1,"ok":false,"error":{"code":"NotHeld","message":"left 当前没有按下，无法抬起"}}
```

`startedAt` / `scheduledAt` / `visualEndAt` 都是**会话开始后的毫秒数**（与 `status.now` 同基准）。`lateMs` 是实际开始时间相对计划开始时间的滞后量——这是实时模式里最重要的观测值：它告诉你"这条命令比计划晚了多少"，据此可以判断客户端发送节奏是否跟得上。

`queueDepth` 是收到这条命令时仍在排队的命令数。

### event commandStarted

命令真正开始执行时会先发一条事件，再在结束时发 ack：

```json
{"type":"event","event":"commandStarted","id":1,"action":"move","startedAt":0.551,
 "scheduledAt":0.551,"lateMs":0,"visualEndAt":600.551,"queueDepth":0}
```

### status / sync

```json
{"type":"status","active":true,"id":1,"pending":0,"now":200.4,"cursor":{"x":300,"y":300},
 "held":{"buttons":[],"keys":[]},"commands":3,"frames":12,"base":0.551,"endMs":600.551,
 "progressMs":199.8}
```

### probe

```json
{"type":"probe","id":5,"ok":true,"point":{"x":3805,"y":30},"elapsedMs":37.49,"detail":"已定位元素"}
```

### closed：会话结束

```json
{"type":"closed","reason":"shutdown","commands":3,"frames":12,"elapsedMs":901.6,
 "held":{"buttons":[],"keys":[]},"released":{"buttons":0,"keys":0}}
```

`reason` 取值：`eof`（stdin 关闭）、`shutdown`、`idleTimeout`、`cancelled`（Ctrl+C 或控制台关闭）、`error`。退出码：0 正常、2 协议/脚本无效、3 执行失败、4 环境不满足、130 被取消。

## 时序语义

实时模式的核心规则只有两条：

1. **串行**：一条命令的视觉时长结束（`visualEndAt`）之前，下一条不会开始。
2. **不重叠、不丢失**：排队中的命令按到达顺序执行；迟到的命令照常执行，只是 `lateMs > 0`，绝不会被静默丢弃。

每条命令的计划开始时刻：

```
请求时刻 = at （给了 at）
         = 上一条命令的 visualEndAt + after （给了 after）
         = 当前帧时刻 （都没给）
实际开始 = max(请求时刻, 当前帧时刻)
```

因为没有 `at` 时是"上一命令结束时才开始"，所以**不让命令重叠的方式就是不抢跑**：客户端发完一条后，等 ack（`await=input`）、或至少等 `visualEndAt` 之前不再发下一条，就能保证 `lateMs≈0`。

典型用法：

- **连续动作**：`move` → `click` → `wait` 逐条发，等各自的 ack。`click` 默认 `await=input`，ack 在点击完成后返回。
- **需要衔接瞬态界面**：`{"step":{"action":"click"},"await":"visual"}` —— 视觉点按结束就返回 ack，比默认更早，把"界面反应时间"留给调用方自己用 `wait` 或下一次 `click` 覆盖。
- **批量下发但要错开时机**：给后续命令加 `after`（相对上一条结束）或 `at`（绝对时刻）。
- **不想等**：`"await":"none"` 立刻返回 ack（命令仍在后台按队列执行）。

### await 三种模式

| 值 | ack 时机 | 适合 |
| --- | --- | --- |
| `input`（默认） | 命令的输入注入与视觉动画都完成时 | 绝大多数动作；保证"点下去"已在系统里生效 |
| `visual` | 视觉动画结束、输入注入完成时（点击类会早于 `input`） | 需要尽快衔接界面反应的场景 |
| `none` | 命令排入队列、计划时刻确定后立即返回 | 下发一串连续动画，不关心逐条完成 |

## 目标（target）

`target` 与批量模式完全同义：在命令**开始执行时**才去定位元素，把坐标交给本次命令。因此目标可以在"现在还不存在、稍后会出现"的时候先发命令，实际解析发生在真正执行的那一刻。

```json
{"by":"automationId","value":"submit","window":"登录"}
```

- `by` 取值：`automationId`、`name`（都需要 `uia` 后端）、`selector`（需要 `cdp` 后端）。
- `window` 可选，只在标题匹配的窗口内查找（UIA 场景下能显著提速）。
- 解析成功后会缓存，key 是 `(by, window, value)`，并记录命中时的窗口句柄与窗口矩形快照；同一目标后续命令直接命中缓存（`--live-no-target-cache` 可关闭）。
- 缓存有效期 500ms。命中前会校验窗口仍存在且矩形未变，窗口移动/关闭后自动失效并重新解析，避免点到旧坐标；锚不到具体窗口（例如只给坐标）时不写缓存。
- 解析失败不写缓存；超过 `--live-target-timeout` 的解析结果会被丢弃并回 `TargetTimeout`。

各后端的差异：

| 后端 | `automationId` / `name` | `selector` | 说明 |
| --- | --- | --- | --- |
| `wm` | 不支持（`Unsupported`） | 不支持 | 只做窗口消息与坐标点击 |
| `uia` | 支持 | 回 `Unsupported` | 单次 UIA 查询，桌面元素很多时可能耗时数百毫秒到数秒，`--live-target-wait` 不会让它轮询 |
| `cdp` | 回 `Unsupported` | 支持 | 按 `--live-target-wait` / 100ms 轮询；需要浏览器以 `--remote-debugging-port` 启动 |

## 错误码

| code | 含义 | 客户端建议 |
| --- | --- | --- |
| `InvalidJson` | 行不是合法 JSON、字段类型错误、`id`/`after`/`at` 非法 | 修帧重发；这条未执行 |
| `InvalidScript` | `step` 不符合 Schema 或语义（未知字段、缺少必填、未知 action） | 修 step 重发；这条未执行 |
| `FrameTooLarge` | 单行超过 1 MB | 拆分命令 |
| `QueueFull` | 排队命令超过 256 条 | 等 ack 再发，或改用 `after`/`at` 控制节奏 |
| `AlreadyHeld` | 重复按下同一键/按钮 | 用 `status.held` 或 `sync` 先查询 |
| `NotHeld` | 抬起一个当前没有按下的键/按钮 | 同上 |
| `TargetUnavailable` | 元素没找到（或后端明确说不支持该目标） | 检查 `by`/`value`/`window`，可用 `probe` 单独试 |
| `TargetTimeout` | 定位耗时超过 `--live-target-timeout` | 放宽阈值或用 `window` 缩小范围 |
| `Unsupported` | 该后端不支持这种目标/动作 | 换后端或改坐标 |
| `Backend` | 输入注入失败（窗口不响应、键盘被 Chromium 拒绝等） | 换后端或换目标 |
| `Cancelled` | 被 `cancel`、`shutdown force`、Ctrl+C 取消 | 这条不会执行 |
| `ShuttingDown` | 收到优雅 `shutdown` 后仍发命令 | 停止发送，等 `closed` |

命令级失败（`AlreadyHeld`/`NotHeld`/`TargetUnavailable`/`Backend` 等）**只取消当前命令和已排队的命令**（排队的会收到 `Cancelled`），会话本身继续，可以继续发新命令。

## 生命周期

1. 启动 → 输出 `ready`。
2. 按需发送命令，读 `ack` / `event` / `status`。
3. 结束方式：
   - 发 `{"op":"shutdown"}`：排空已收命令后关闭；
   - 关闭 stdin（EOF）：排空已收命令后关闭，`reason="eof"`；
   - `--live-idle-timeout` 到期：取消在跑命令并关闭；
   - Ctrl+C / 控制台关闭：立刻取消并关闭，退出码 130。
4. 关闭前总会输出 `closed`（含释放了多少按键/按钮），然后进程退出。

## 客户端示例（Python）

```python
import json, subprocess, sys

proc = subprocess.Popen(
    [r"build\gsim-cpp.exe", "live", "--backend", "wm", "--live-idle-timeout", "30000"],
    stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=False)

def send(frame):
    proc.stdin.write((json.dumps(frame, ensure_ascii=False) + "\n").encode("utf-8"))
    proc.stdin.flush()

def read():
    return json.loads(proc.stdout.readline().decode("utf-8"))

assert read()["type"] == "ready"

for step, ident in [
    ({"action": "move", "x": 420, "y": 300, "duration": 600}, 1),
    ({"action": "click", "target": {"by": "automationId", "value": "submit"}}, 2),
]:
    send({"id": ident, "op": "command", "step": step})
    while True:
        frame = read()
        if frame.get("id") == ident and frame["type"] == "ack":
            assert frame["ok"], frame
            break

send({"op": "shutdown"})
while True:
    frame = read()
    if frame["type"] == "closed":
        break
print("done", frame["reason"])
```

## 已知限制

- **命令不可撤回**：已经开始的命令只能 `cancel`（取消后续动作），不能"恢复"已注入的输入。
- **取消精度是一帧**（约 16ms）：取消后最多再派发一帧内的动作。
- **UIA 定位不可中断**：单次 UIA 查询是同步调用，`--live-target-timeout` 只是事后判定，不会打断正在进行的查询。
- **`wm` 不能做元素目标**；**键盘在 Chromium 窗口中会被拒绝**，需要 `cdp` 后端。
- **不移动真实系统光标**：与批量模式一致，`physical` 后端始终拒绝。
- 实时模式不写脚本、不读脚本；`defaults.json` 只提供视觉/动画/键盘的默认值。
