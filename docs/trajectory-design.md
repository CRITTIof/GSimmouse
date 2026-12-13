# 鼠标轨迹系统设计

状态：设计稿（2026-12-12 决策已确认，尚未实现）。

目标：在现有 `move`/`drag` 之外增加一套轨迹能力，支持圆、椭圆、圆弧、贝塞尔、点列、正弦波、螺旋、Lissajous、玫瑰线等内置形状，以及以光标或屏幕中点为原点的自定义函数图像；轨迹既要画得出来，也要按采样真正注入目标窗口。

## 1. 已确认决策

| 决策点 | 结论 |
| --- | --- |
| 协议入口 | 新增 `trace` 动作；`move` 保持直线语义不变 |
| 第一版范围 | 10 组核心轨迹 + `chain` 复合轨迹 |
| 输入注入 | 默认 16ms 采样注入，与 `drag` 一致 |
| 时间模型 | `duration` + `repeat` + 逐圈缓动；新增 `options.defaultTraceMs = 1600`；`pace` 可选弧长匀速 |
| 原点 | `cursor` 为默认；另支持 `screenCenter`、`primaryCenter`、显式点、`offset` |
| 坐标系 | 统一数学系：y 向上、角度逆时针；渲染时翻 y |
| 起点接近 | `approach: "auto"`，距离大于 0.5px 时先直线接近 250ms；可设 0 瞬移 |
| 自定义函数 | `y=f(x)`、参数式、极坐标三种形式；数学单位 × `scale`，另支持 `fit` |
| 非法点 | 构建期严格报错并指出参数值；可选 `onInvalid: "skip"` 跳段 |
| 拖拽轨迹 | P2 再做，P1 不实现 |
| 跨窗口注入 | `trace.window` 可固定窗口；未指定时每个采样点按位置解析 |

## 2. 统一模型

所有轨迹归一化为参数曲线：

```
P(u) = (x(u), y(u))，u ∈ [u0, u1]
```

一个 `trace` 步骤由三段组成：

1. 可选的接近段：从当前光标直线移动到 `P(u0)`；
2. 轨迹主体：按 `repeat` 重复若干遍，每遍内部按缓动取参数，再离散成折线；
3. 输入采样：沿时间轴取采样点，逐点注入 `Move` 动作。

几何层只负责“把曲线变成点”，时间层只负责“把参数变成时间”，输入层只负责“把时间点变成动作”。三层解耦后，新增形状只需要提供解析式或点列，不必碰时间轴和注入逻辑。

轨迹的视觉实现复用现有 `Segment` 折线：每个采样点之间是一个 `Linear` 缓动的段，曲线形状由点密度保证。渲染、拖尾、转向角、快照都不需要改动。

## 3. 坐标系与原点

### 3.1 坐标约定

- 屏幕坐标：x 向右，y 向下，与现有 Win32 坐标一致。
- 数学坐标：x 向右，y 向上，角度逆时针；所有预设形状和函数表达式都按数学坐标定义。
- 落屏：`screenX = originX + x`，`screenY = originY - y`。
- 预设形状的角度参数默认用**度**，可设 `angleUnit: "rad"`；函数表达式一律用**弧度**。
- `offset` 在落屏之后施加，单位是屏幕像素，y 正方向向下；它与数学坐标的 y 相反，文档和示例必须写清楚。

### 3.2 原点

| 取值 | 含义 |
| --- | --- |
| `"cursor"`（默认） | 构建时的虚拟光标位置；live 模式为当前光标 |
| `"screenCenter"` | 虚拟桌面包围盒中心，与单鼠标脚本的初始光标一致 |
| `"primaryCenter"` | 主显示器矩形中心，多显示器下更符合直觉 |
| `{"x": 200, "y": 120}` | 显式屏幕坐标点 |
| `offset: {"x": 10, "y": -20}` | 在选定原点基础上偏移，屏幕像素 |

注意：整脚本模式的时间轴只构建一次，`cursor` 取的是**构建时**位置；多任务/蜂群模式按任务起点分别构建，`cursor` 取该任务起点。这一点写入使用手册，避免用户误以为每帧跟随。

### 3.3 起点接近

闭合形状（圆心 = 原点）的起点在圆周上，不可能等于当前光标，因此需要 approach：

- `approach` 省略时等价于 `"auto"`：距离大于 0.5px 时先以 250ms 直线接近 `P(u0)`，再开始轨迹；距离很近时直接开始。
- `approach: 0`：瞬移，触发既有 teleport 特效。
- 也可写成对象：`{"duration": 300, "easing": "linear"}`。
- 接近段是直线，不受轨迹形状的 `easing` 影响；总时长 = 接近时长 + 轨迹时长。
- 接近段也按注入策略采样（`sampled` 时 16ms 一点），避免目标程序只看到起点跳变。

## 4. 脚本协议

### 4.1 trace 步骤

```json
{
  "action": "trace",
  "duration": 1600,
  "easing": "linear",
  "window": "记事本",
  "trace": {
    "type": "circle",
    "radius": 120,
    "startAngle": 0,
    "clockwise": false,
    "repeat": 2,
    "origin": "cursor",
    "approach": 250,
    "samples": 100
  }
}
```

- `duration`、`easing`、`window` 与现有 `move` 同级，保持脚本风格一致；`trace` 不接受 `target`。
- `trace` 内的通用字段：
  - `origin`：见 3.2；
  - `offset`：`{x,y}`，屏幕像素；
  - `repeat`：1–1000，默认 1；
  - `reverse`：布尔，反向走参数域；
  - `pace`：`"time"`（默认）或 `"arcLength"`；
  - `segments`：几何折线点数，默认 256，范围 2–4096；
  - `samples`：注入采样点数，默认 `clamp(ceil(总时长/16), 8, 1000)`；
  - `inject`：`"sampled"`（默认）、`"final"`、`"none"`；
  - `angleUnit`：`"deg"`（默认）或 `"rad"`，仅影响预设形状的角度参数。
- `duration` 必须大于 0；需要瞬移请使用 `move`，或写 `approach: teleport` 让接近段瞬移。
- `repeat` 对开放曲线（函数、波、贝塞尔等）意味着每遍结束后跳回起点；闭合曲线则无缝衔接。

### 4.2 内置形状

参数一律是屏幕像素（除非注明“数学单位”）；角度默认度。

| type | 参数 | 说明 |
| --- | --- | --- |
| `points` | `points: [[x,y],...]`, `closed`, `smooth: "none"\|"catmull"`, `tension` | 任意路径；Catmull-Rom 过点平滑 |
| `bezier` | `p0..p3`（相对原点，p0 默认 `[0,0]`） | 三次贝塞尔 |
| `quadratic` | `p0,p1,p2` | 二次贝塞尔 |
| `circle` | `radius`, `startAngle`, `clockwise: true\|false`（默认 false，即逆时针） | 整圆 |
| `ellipse` | `radius`（`rx = ry = radius` 的简写）, `rx`, `ry`, `rotation`, `startAngle`, `clockwise` | 旋转椭圆 |
| `arc` | `radius`（`rx = ry = radius` 的简写；与显式 `rx`/`ry` 同现时以显式值为准并在 stderr 告警）, `startAngle`, `sweep`（带符号） | 正扫为逆时针 |
| `wave` | `amplitude`, `wavelength`, `length`, `phase`, `decay`, `axis: "x"\|"y"` | `decay>0` 即阻尼振荡；`axis` 为前进方向 |
| `spiral` | `spiralKind: "archimedean"\|"log"`（兼容 `"logarithmic"`，规范化为 `log`）, `turns`, `startRadius`, `endRadius`, `clockwise` | 螺旋 |
| `lissajous` | `ampX`, `ampY`, `freqX`, `freqY`, `phase`, `turns` | 编织/8 字轨迹 |
| `rose` | `radius`, `k`, `turns` | `r = radius·cos(kθ)`；`k` 整数时花瓣数约为 `k` 或 `2k` |
| `function` | 见第 5 节 | 自定义函数图像 |
| `chain` | `parts: [...]` | 复合轨迹，见 4.3 |

补充约定：

- `circle` 从 `startAngle` 出发逆时针（或顺时针）走一整圈；`repeat` 控制圈数。
- `arc` 的 `sweep` 正负决定方向，`|sweep| ≤ 360`；超过 360 按校验错误处理，避免与 `circle` 语义重叠。
- `ellipse` 的 `rotation` 是数学坐标系下的逆时针旋转角。
- `wave` 的 `x` 从 0 到 `length`，`y = amplitude·e^(-decay·x/length)·sin(2πx/wavelength + phase)`；`axis:"y"` 时交换 x/y。
- `spiral` 的 `turns` 可为小数；`startRadius`/`endRadius` 相等时退化为圆。
- `lissajous` 的 `freqX`/`freqY` 允许半整数；默认 `turns: 1`（θ 0..2π）。
- `rose` 默认 `turns: 1`；`k` 为奇数时一圈会重描花瓣，若不想重复可设 `turns: 0.5`。
- `points` 的点相对原点；`smooth:"catmull"` 使用均匀 Catmull-Rom，端点切线用首末段外推。

### 4.3 chain 复合轨迹

`chain` 把多个子轨迹首尾相连，解决“圆接贝塞尔接函数图”这类组合需求：

```json
{
  "action": "trace",
  "trace": {
    "type": "chain",
    "origin": "cursor",
    "parts": [
      {"type": "circle", "radius": 80, "duration": 1200},
      {"type": "bezier", "duration": 800, "p0": [0, 0], "p1": [0, -120], "p2": [240, -120], "p3": [240, 0]},
      {"type": "wave", "duration": 1000, "amplitude": 40, "wavelength": 120, "length": 240, "axis": "x"}
    ]
  }
}
```

- 每个 part 必须有 `duration`；`reverse`/`pace`/`easing` 可单独覆盖：`reverse` 决定该段走向，`pace` 决定段内速度曲线（缺省继承外层），`easing` 决定段内插值（缺省继承步骤级）；外层 `reverse` 仍翻转整遍链。
- 默认 `anchor: "origin"`：每段都以步骤原点为基准，段与段之间不自动衔接；设为 `"previous"` 时后一段整体平移，使其 `P(u0)` 正好落在前一段终点，用于拼接连续路径。
- 注意：当前实现只认布尔 `clockwise`，写 `direction: "ccw"|"cw"` 不会被识别（未知字段按缺省处理）。
- 默认不做切线连续（`join:"cut"`）；拐角处的速度方向突变是预期行为。P2 再考虑 `join:"smooth"`。
- part 内不允许嵌套 `chain`；每个 part 可覆盖自己的 `origin`，而 `inject`/`samples`/`repeat`/`window` 由外层统一控制。
- 步骤级 `duration` 必须省略，总时长 = Σ(part.duration) × repeat；校验时若同时出现则报错。
- 接缝处不重复注入同一点；采样点去重，但每段终点保留。

## 5. 自定义函数

### 5.1 三种形式

```jsonc
// y = f(x)
{"type":"function","form":"yOfX","expr":"log(x)","xMin":1,"xMax":100,
 "scale":3,"origin":"cursor"}

// 参数式
{"type":"function","form":"parametric","tMin":0,"tMax":6.283185307179586,
 "xExpr":"120*cos(t)+40*cos(3*t)","yExpr":"120*sin(t)-40*sin(3*t)",
 "origin":"screenCenter"}

// 极坐标
{"type":"function","form":"polar","thetaMin":0,"thetaMax":6.283185307179586,
 "rExpr":"100*cos(3*theta)","origin":"cursor","onInvalid":"error"}
```

- `yOfX`：`expr`、`xMin`、`xMax`；域内等分 `segments` 点，`x` 按数学单位解释。
- `parametric`：`xExpr`、`yExpr`、`tMin`、`tMax`；`t` 为数学单位，另提供 `u∈[0,1]` 方便写归一化式。
- `polar`：`rExpr`、`thetaMin`、`thetaMax`；`r` 为数学单位，允许为负（点落在反方向）。
- 三种形式都可用 `vars` 引入常量：`"vars": {"a": 1.5, "k": 3}`，表达式里写 `a*k*x`。
- `reverse: true` 时从域末端走到域首端；轨迹仍是同一条曲线，只是方向相反。

### 5.2 单位与缩放

- `scale`：数学单位到屏幕像素的比例，可写单个数（各向同性）或 `[sx, sy]`；默认 1。
- `fit`：按采样包围盒（Tukey 围栏，剔除极点附近的离群值）计算各向同性缩放，把图像塞进指定像素框；只缩不放，曲线超出框时按框等比缩小：

```json
{"fit": {"width": 480, "height": 320, "padding": 8}}
```

- `scale` 与 `fit` 互斥，同时出现按校验错误处理。
- 默认 `scale: 1` 时 `log(x)` 在 x∈[1,100] 上高约 4.6px，肉眼不可见；示例与文档统一用 `scale` 或 `fit`，避免用户以为函数没生效。

### 5.3 表达式语言

自研递归下降解析器，零第三方依赖：

- 变量：`x`（yOfX）、`t`（参数式）、`theta`（极坐标）、`u`（归一化 0..1）、`vars` 中的自定义常量。
- 常量：`pi`、`tau`、`e`。
- 运算：`+ - * / % ^`、括号、一元负号；`^` 右结合，`%` 为浮点取模。
- 函数：`sin cos tan asin acos atan atan2 sinh cosh tanh exp log log2 log10 sqrt abs pow min max floor ceil round sign clamp mod lerp smoothstep`。
- `log` 是自然对数；`log10`、`log2` 单独提供。**不支持隐式乘法**，`2x` 必须写 `2*x`。
- 不支持比较、赋值、循环、递归、字符串、文件或网络访问；表达式是纯函数。
- 限制：源码长度 ≤ 4096 字符，AST 节点 ≤ 2048，嵌套深度 ≤ 64；超限在编译期报错。

### 5.4 非法值与数值保护

- 默认 `onInvalid: "error"`：采样时任一参数点求值失败、或坐标非有限（`|坐标| > 1e6`）即报错并指出参数值，
  例如 `轨迹在参数 0 处无法求值（…）。`；改为 `"skip"` 时该点标为无效，曲线在此断开，但时间片仍保留，总时长不塌缩。
- 极点断开：函数轨迹逐对检查相邻采样点之间是否夹着垂直渐近线。判据是在区间内用三分法逼近 `|f|` 的极限：
  幅值连续多轮放大、总体放大超过 8 倍、且末端幅值超过 1e4 才判为极点（有界的窄尖峰如 `1/(x*x+0.01)` 不会被误断）。
  命中时把极点两侧的采样点都标为无效，因此 `1/x`、`tan(x)`、`1/x²` 不会再画出贯穿绘图区的假竖线。
- 区间内部落在定义域外（例如 `sqrt(x)` 跨过 0）同样断开；若断开后没有任何有效点，报错
  `轨迹的全部采样点都落在极点附近；请提高 segments 或调整参数区间。`
- `fit` 用 Tukey 围栏（`Q1-3·IQR` / `Q3+3·IQR`）计算包围盒，极点附近的离群采样不参与缩放并被标记为无效；
  没有离群值时围栏覆盖全部数据，结果与 min/max 一致。`fit` 只等比缩小、不放大。
- 断点后的第一个有效点若开启动画瞬移（`animations.teleportMs > 0` 且未按键），时间轴记一次瞬移：
  光标直接出现在分支起点，不会沿直线扫过极点；未开启动画时按普通插值前进。
- 表达式在 `checkSemantics` 阶段编译；`validate` 还会用虚拟屏幕中心构建一次 Timeline 探针，因此极点、越界、注入超限在 `validate` 就会暴露，而不是等到 `run` 中途。

## 6. 时间语义

- `duration`：一整遍参数域的时长（毫秒），默认 `options.defaultTraceMs`，范围 0–600000。
- `repeat`：整遍重复次数，1–1000；总时长 = `duration × repeat`（chain 为 Σ 各段时长 × repeat）。
- 逐圈缓动：第 i 圈的局部进度 `local = t/duration × repeat - i`，参数取
  `u = u0 + (u1-u0) · ease(local)`。这样每一圈的加速/减速形状一致，不会出现“第一圈快、最后一圈慢”。
- 每圈采样点按时间等分，采样点之间用 `Linear` 段连接，避免双重缓动。
- `pace: "arcLength"`：先建参数到弧长的单调表，令 `ease(local)` 作用在弧长进度上，再反查参数，实现“按弧长匀速 + 起停缓动”。默认 `"time"`。
- `reverse` 在参数域上交换 u0/u1；`repeat` 时每遍都从起点重新走。
- 开放曲线重复时，上一遍终点到下一遍起点是瞬移；闭合曲线无此问题。
- `options.speed` 仍然作用于整条时间轴，轨迹时长与其它动作一致被缩放。

## 7. 输入注入与窗口

### 7.1 采样注入

- 默认 `inject:"sampled"`，从第一个采样点开始逐个派发 `Move` 动作，目标间隔 16ms；最后一点必发，保证终点准确。
- 相邻两点距离小于 0.5px 时跳过该动作，但段仍然保留，时间不塌缩。
- `inject:"final"` 只发终点，行为与现有 `move` 一致；`inject:"none"` 完全不注入，只更新虚拟光标，用于纯演示。
- 每个步骤的动作总数上限 600（含接近段）；超过时报错而不是静默截断，避免轨迹悄悄只画一半。
- 过短轨迹至少 8 个采样点；总注入次数上限 599，超限直接报错。

### 7.2 窗口解析

现有 `WmBackend::resolve` 在未持键时每次都用 `WindowFromPoint`；轨迹一旦离开窗口（例如在桌面上画大圆），采样点会报“该位置没有可接收输入的窗口”。因此：

- `trace.window`（标题片段）表示**固定注入窗口**：每次注入时按标题查找窗口，`ScreenToClient` 后投递 `WM_MOUSEMOVE`，整段轨迹都投递给该窗口，坐标可以超出窗口矩形（与真实捕获时一致）。
- 未指定 `window`：每个采样点按位置解析窗口，行为与真实鼠标一致，跨窗口会切换接收窗口；落到桌面则报错。
- 固定窗口按标题做包含匹配，不做元素选择器解析，因此不依赖 UIA/CDP。
- 接近段同样投递给固定窗口，视窗移动时整条轨迹跟随。
- 持键轨迹属于 P2；实现时必须遵守“一次持键事务不能切换资源”，跨窗口直接失败并给出既有文案。

### 7.3 后端

- `wm`：主路径。
- `uia`：坐标移动复用 wm 的鼠标消息，可用。
- `cdp`：不支持坐标移动，`trace` 在校验期报错：
  `cdp 后端不支持坐标轨迹；请使用 wm 或 uia 后端`。
- `physical`：沿用现有占位拒绝逻辑。

## 8. 与现有代码的接入点

| 位置 | 改动 |
| --- | --- |
| `src/script.h` | `Step::Kind` 增加 `Trace`；新增 `TraceSpec`（variant/多字段结构）、`TraceOrigin`、`FunctionSpec`；`Options` 增加 `defaultTraceMs = 1600` |
| `src/script.cpp` | `parseStepValue` 增加 `trace` 解析；`options` 解析增加 `defaultTraceMs`；`checkSemantics` 增加表达式编译/域预检、时长/采样/上限/后端检查；`estimateDurationMs` 增加 trace 分支 |
| 新增 `src/expr.h/.cpp` | 词法、递归下降、AST、求值、错误定位；限制长度/节点/深度 |
| 新增 `src/trace.h/.cpp` | 内置形状、贝塞尔、点列、函数三形式、chain、折线离散、弧长表、采样时间点、动作估算 |
| `src/timeline.cpp` | `Timeline::build` 增加 `Trace` 分支：approach 段 → 逐圈折线段 → 采样 `ActionKind::Move`；步骤描述 |
| `src/timeline.h` | 如需缓存 trace 几何，增加内部结构；`Segment` 保持不变 |
| `src/main.cpp` | `validate` 用虚拟屏幕中心构建 Timeline 探针；Move 派发按 `action.window` 走 `moveWindow`；`describePlan` 输出轨迹摘要 |
| `src/live.cpp` | `parseStepValue` 支持 trace；`stepKindName` 增加名称；CDP 显式后端时拒绝 |
| `src/backends.h/.cpp` | `Backend::moveWindow` 虚接口：wm 按标题定位并逐点 `ScreenToClient` 投递，uia 透传，cdp/其它默认报错 |
| `src/multi_mouse.cpp` | 采样动作照常逐条走 `inputResource`；`avoidUserCursor` 仅在距真实光标较近时检查；P2 的拖拽轨迹在此扩展 |
| `schema/script.schema.json` | 新增 `traceStep` 与 `$defs`（origin、function、各形状参数）；steps 的 `oneOf` 增加引用；保持 `additionalProperties: false` |
| `config/defaults.json` | 增加 `defaultTraceMs`；同步 `tests/defaults-embedding-test.ps1` 的预期 |
| `docs/usage.md` | 新增轨迹章节、表达式语法、坐标约定、上限 |
| `README.md` | 功能列表增加轨迹一项 |
| `samples/*.json` | `trace-circles.json`、`trace-bezier.json`、`trace-function.json`、`trace-chain.json` |
| `tests/trajectory-validation.ps1` | 21 个用例：12 种形状、函数三形式、chain、window、表达式错误、越界、注入上限、CDP 拒绝等 |
| `tests/trace-test.cpp` + `run-trace-tests.ps1` | 几何回归：圆、chain 锚定、函数 fit 边界、极点断开与误判防护 |

### 8.1 构建期与 validate

`validate` 做 Schema + `checkSemantics`，并在返回成功前用虚拟屏幕中心构建一次 Timeline 探针，覆盖表达式编译、域预检、`fit` 包围盒、越界、注入上限等错误；`run` 在真实起点处重新构建时间轴。

### 8.2 多鼠标与蜂群

- 采样动作天然带 `stepIndex` 与 `cursorId`，多轨仲裁、取消、快照不需要特殊处理。
- `avoidUserCursor` 对 100+ 个采样点逐个检查会浪费；实现时先判距离，超过冲突半径直接跳过检查。
- `trace` 默认**不参与** auto-mouse 的“按距离选择执行者”，否则“以光标为原点”会自相矛盾；需要时可另加 `select: true`（P2）。
- 蜂群任务目前只支持 `move`；轨迹加入任务属于 P2。

## 9. 校验与错误

语义/构建期错误示例（中文，延续现有风格）：

- `trace.type 未知：flower`
- `trace 表达式无法解析（第 7 个字符）：缺少右括号`
- `trace 表达式在 x=0 处产生非有限值；请调整 xMin 或使用 onInvalid:"skip"`
- `trace 的 xMin 必须小于 xMax`
- `trace 的 scale 与 fit 不能同时设置`
- `trace 在 CDP 后端不可用；CDP 只支持元素目标`
- `trace 生成了 741 个注入动作，超过上限 600；请减少 duration/samples`
- `chain 各段 duration 合计 3000ms 与步骤 duration 不一致`
- `chain 不允许嵌套 chain`
- `找不到标题包含 "..." 的窗口`（固定窗口在注入时解析）
- `trace 的圆弧 sweep 超出 ±360°，整圆请使用 circle`

执行期沿用现有后端错误，例如 `原鼠标接收窗口已失效`、`(x, y) 处没有可接收输入的窗口`、`持键事务不能切换目标资源`。

## 10. 性能与上限

- 构建成本：几何 `segments`（≤4096）次表达式求值 + 采样 `samples`（≤600）次；AST 解释执行，单次构建在毫秒级。
- 动作数：每步 ≤600，与 drag 的 120 上限同阶；多轨同时运行仍由仲裁器串行派发，不改变既有调度模型。
- 渲染：每步折线段最多 4096，但 `frameAt` 只在当前步骤内查找；常规 256 段对 60fps 无压力。
- live 模式每步重建一条 mini timeline，表达式编译可缓存（按表达式文本哈希），避免实时输入时重复编译。
- 快照：轨迹是确定性的（无随机；P2 的 randomWalk 必须带 `seed`），同一脚本同一时刻的快照应一致；但既有文档已说明光标抗锯齿会让字节不同，回归用像素差。

## 11. 实施计划

### P1（本次设计范围）

- [ ] 新增 `src/expr.h/.cpp`：解析、AST、求值、错误定位、限制。
- [ ] 新增 `src/trace.h/.cpp`：形状、贝塞尔、点列、函数三形式、chain、离散、弧长表。
- [ ] `script.h/.cpp`：Step、TraceSpec、Options、解析、语义校验、时长估算。
- [ ] `timeline.cpp`：trace 分支、折线、采样动作、步骤描述。
- [ ] 固定窗口注入接口与 main/live 接入。
- [ ] schema、config/defaults、docs、README、samples。
- [ ] `tests/trace-validation.ps1`，并回归现有取消、默认值、多鼠标测试。

### P2

- 拖拽轨迹（按住键画圆/贝塞尔，复用 trace 几何，遵守持键单资源约束）。
- `join:"smooth"`、命名轨迹复用（`paths` + `trace:"name"`）、蜂群任务中的轨迹。
- `spirograph`、`superellipse`、`projectile`、`randomWalk`（固定 seed）、`drag` 轨迹。
- 弧长匀速的性能优化与自适应采样。

### P3

- 3D 投影（螺旋/环面纽结）、跟随另一只鼠标、录制回放、手写笔画、最小 jerk + 抖动的人性化轨迹。
- 人性化轨迹只按测试用途记录，不在文档中宣传规避检测。

## 12. 验证计划

- `build\gsim-cpp.exe validate samples\trace-*.json` 全部通过，且坏样例返回退出码 2。
- `--dry-run` 打印的预计时长与动作数符合预期；`--snapshot` 在固定时刻输出稳定几何。
- 真实窗口手工验证：记事本里画圆，目标窗口收到连续 `WM_MOUSEMOVE`；设置 `window` 后半径超出窗口也不报错，移动窗口后轨迹仍落在窗口坐标系内；不设 `window` 且画到桌面时得到预期错误。
- 取消：`--cancel-after` 在轨迹中途取消，确保所有已按下按钮被释放、退出码稳定。
- 回归：现有 `samples/*.json`、`tests/*-validation.ps1`、取消测试、默认值内嵌测试。

## 13. 边界与非目标

- 不控制真实系统光标；`physical` 后端仍是占位拒绝。
- CDP 后端不支持坐标移动，轨迹不试图绕过这一限制。
- 一次持键事务只能访问一个窗口，拖拽轨迹跨窗口必须失败而不是悄悄切换。
- 表达式不是通用脚本语言，不提供变量赋值、循环、递归、IO。
- 轨迹的视觉位置与注入位置来自同一组采样点；`inject:"none"` 是显式例外。
- 多显示器坐标可为负；数学坐标翻 y 的规则在所有象限一致。
- 高 DPI 下坐标是物理像素，轨迹尺寸参数也按物理像素解释；不引入 DIP 换算。

## 10. 实现状态

已实现：12 种内置形状、函数三形式、fit（Tukey 围栏）、极点断开与断点瞬移、chain（默认 anchor: origin）、repeat/reverse/pace、approach、window 固定窗口、采样注入、单步动作上限 599、validate 探针、schema/config/samples/文档/测试。

已验证：`build.ps1` 通过；四个 trace 样例 validate 通过；`tests/trajectory-validation.ps1` 21 项全过；`tests/trace-test.cpp` 几何回归全过；既有 multi-mouse / auto-mouse / swarm / keyboard / defaults-embedding 套件通过；取消测试在 trace 样例上通过。

限制：CDP 后端拒绝 trace；`uia` 的固定窗口移动复用 wm 消息，元素目标仍按 UIA 解析；`physical` 未实现；高频率采样的 `WM_MOUSEMOVE` 依赖目标窗口消息循环，UIPI 更高权限窗口需以更高权限运行。
