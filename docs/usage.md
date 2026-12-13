# GSimmouse 使用手册

GSimmouse 是 Windows C++20 命令行程序。它读取 JSON 脚本，绘制虚拟鼠标和键盘提示，并通过窗口消息、UI Automation 或浏览器 CDP 向目标窗口发送输入。默认不会移动真实系统光标；physical 后端当前始终拒绝真实系统输入。

## 1. 构建与运行

在 PowerShell 7、MSVC 和 Windows SDK 环境中执行：

    pwsh build.ps1
    build\gsim-cpp.exe validate samples\hello.json
    build\gsim-cpp.exe run samples\hello.json

脚本根对象必须包含 version: 1，并且在 steps、mice、tasks 中选择一个执行主体。name 和 description 用于日志和说明。

## 2. 配置继承规则

根级 options 是默认配置。mice[] 或 tasks[] 中的 options 只覆盖该鼠标或任务明确写出的字段，其余字段继续继承根配置。动作中的 duration、easing、button 等再覆盖轨道配置。构建时把 config/defaults.json 嵌入 EXE，运行不依赖当前目录下的配置文件；用户覆盖位于 LocalAppData。

同一脚本只能使用一种执行结构：普通脚本用 steps，显式多鼠标用 mice，蜂群用 tasks。蜂群要求 options.swarm.enabled 为 true；蜂群与 autoMouse 不能同时启用。

根对象字段如下：

| 字段 | 必填 | 说明 |
|---|---|---|
| $schema | 否 | 可填写 schema/script.schema.json 的位置，供编辑器补全和校验 |
| version | 是 | 当前固定为 1 |
| name | 否 | 脚本名，最长 120 字符 |
| description | 否 | 脚本说明，最长 2000 字符 |
| options | 否 | 全局配置 |
| steps | 三选一 | 单轨顺序动作，1–10000 项 |
| mice | 三选一 | 显式并行鼠标，1–16 项 |
| tasks | 三选一 | 蜂群任务，1–1000 项 |

## 3. 根 options 完整配置

| 字段 | 类型与范围 | 默认值 | 作用 |
|---|---|---:|---|
| backend | auto / wm / uia / cdp / physical | auto | 输入后端；physical 执行时拒绝 |
| speed | 0.1–10 | 1 | 全局倍速，影响移动、等待、拖拽、按键按住时间及动画 |
| easing | 预设或 cubicBezier | easeOutCubic | 移动和拖拽默认曲线 |
| trail | 布尔值 | true | 是否绘制拖尾 |
| trailMs | 0–5000 毫秒 | 260 | 拖尾残留时间 |
| rippleMs | 0–5000 毫秒 | 320 | 点击、滚动波纹寿命 |
| scale | 0.5–3 | 1 | 虚拟鼠标缩放，不改变坐标 |
| opacity | 0–1 | 0.95 | 虚拟鼠标不透明度 |
| colorSeed | 0–4294967295 | 随机 | 多鼠标配色种子，固定后可复现颜色 |
| cursor | 对象 | 见 3.2 | 光标造型、渐变、描边和拖尾外观 |
| animations | 对象 | 见 3.3 | 出入场、瞬移和左右转向动画 |
| automationNotice | 对象 | 见 3.4 | 四边渐变色条和顶部提示 |
| keyOverlay | 对象 | 见 3.5 | 按键提示字号与背景透明度 |
| autoMouse | 对象 | 见 3.6 | 自动鼠标组及上限策略 |
| swarm | 对象 | 见 3.7 | 蜂群并发、飞行时间和随机种子 |
| userActivity | ignore / pause / cancel | ignore | 检测真实输入后的策略 |
| avoidUserCursor | 布尔值 | false | 用户光标靠近动作点时暂缓注入 |
| conflictRadius | 8–500 像素 | 64 | 避让半径，仅 avoidUserCursor 开启时生效 |
| conflictTimeoutMs | 100–60000 毫秒 | 5000 | 多轨输入冲突等待上限 |
| stopOnError | 布尔值 | true | 为协议保留；当前执行器遇到注入失败仍会停止，设置 false 暂不改变行为 |
| clickHoldMs | 10–2000 毫秒 | 60 | click 和未指定 keyPress.holdMs 的按住时长 |
| defaultMoveMs | 0–60000 毫秒 | 400 | move 省略 duration 时使用；0 为瞬移 |
| defaultTraceMs | 1–60000 毫秒 | 1600 | trace 省略 duration 时使用（chain 由各段时长相加） |
| defaultWaitMs | 0–60000 毫秒 | 250 | wait 省略 ms 时使用 |
| defaultDragMs | 0–60000 毫秒 | 600 | drag 省略 duration 时使用 |
| doubleClickIntervalMs | 50–2000 毫秒 | 500 | 双击间隔 |
| cdpPort | 1–65535 | 9222 | CDP 本地调试端口 |
| cdpUrl | 字符串 | 无 | 多标签页时按 URL 片段选择页面 |
| keyboardWindow | 字符串 | 无 | wm/uia 键盘接收窗口标题片段 |
| showKeys | 布尔值 | true | 是否显示当前按下的键 |

### 3.1 easing

预设包括 linear、easeInQuad、easeOutQuad、easeInOutQuad、easeInCubic、easeOutCubic、easeInOutCubic、easeInOutSine。也可使用 cubicBezier：

    { "type": "cubicBezier", "points": [0.25, 0.1, 0.25, 1.0] }

四个数是 x1、y1、x2、y2；x 必须在 0 到 1，y 允许 -1 到 2。

### 3.2 cursor 外观

| 字段 | 默认值 | 说明 |
|---|---:|---|
| shape | classic | 可写 classic 或 mouse01；当前两者都使用 assets/Mouse01.svg，仅保留两个名称作为脚本兼容入口 |
| primary | #4FD6FF | 渐变起点色，支持 #RRGGBB 或 #AARRGGBB |
| secondary | #0A6EC4 | 渐变终点色 |
| outline | #FFFFFF | 描边颜色 |
| outlineWidth | 1.4 | 描边宽度 |
| trail | #FFFFFF | 拖尾颜色，默认白色 |
| trailOpacity | 0.43 | 拖尾不透明度 |
| trailWidth | 4.5 | 拖尾最大宽度 |
| halo | true | 与光标同色的圆形光晕，默认开启；也可写 `{enabled, radius, opacity}`，radius 默认 22（1 倍缩放下的像素，最大 200），opacity 默认 0.34 |

### 3.3 animations

enabled 默认开启。设为 false 后，出场和卸载渐隐渐显、零时长移动的变小渐隐与变大渐显、左右移动的转向平滑全部关闭；坐标和输入行为仍执行。fadeMs 默认 180，teleportMs 默认 240。

左右移动的转向角由水平速度决定：光标静止时 0°，速度越快角度越大，封顶 20°。速度取最近 140ms 的水平位移平均，因此起步时角度会从 0° 连续长到目标值、停下后自然回正，不需要额外的转向补间；连续快速移动之间也不会闪回 0°。关闭 animations 时改为按每个移动片段的平均水平速度直接取固定角度。

### 3.4 automationNotice

默认开启，显示屏幕四边透明度从低到高的渐变色条和顶部文字。四边统一使用 width，顶部区域高度由 topHeight 控制。

| 字段 | 默认值 | 说明 |
|---|---:|---|
| enabled | true | 关闭提示层；命令行 --no-automation-notice 可覆盖 |
| text | 自动化操作中 | 顶部文字，最长 120 字符 |
| color | #2D9CDB | 色条和顶部提示色，支持 6 位或 8 位颜色 |
| opacity | 0.62 | 提示层整体不透明度 |
| width | 24 | 四边色条宽度，像素 |
| topHeight | 48 | 顶部提示区域高度，24–160 像素 |
| fontSize | 18 | 顶部提示字号，8–72 像素 |

### 3.5 keyOverlay

fontSize 默认 52，范围 12–128；backgroundOpacity 默认 0.73，范围 0–1。

### 3.6 autoMouse

开启后，spawn 是鼠标出现点。每次初始鼠标移动到目标点时，比较当前鼠标到目标点和出现点到目标点的欧几里得距离；出现点更近则在出现点生成新鼠标，由新鼠标执行移动。同一 JSON 中显式定义的初始鼠标及其生成鼠标属于同一组。组内已有鼠标时，初始鼠标再次移动从组内选择到目标点最近的鼠标执行。

| 字段 | 默认值 | 说明 |
|---|---:|---|
| enabled | false | 是否自动生成鼠标 |
| spawn | 无 | 出现坐标 [x,y]，启用时必须提供 |
| maxCount | 8 | 每组上限，包含初始鼠标，范围 1–16 |
| overflow | replaceOldest | 超限时卸载最早的非初始鼠标；stopAdding 表示停止增加 |

### 3.7 swarm

swarm.enabled 为 true 时使用 tasks。每个任务从屏幕四条边随机位置飞入，只执行自己的 steps，完成后飞向随机边缘位置飞出。concurrency 默认 12，范围 1–32；travelMs 默认 600，范围 1–10000；seed 可选，用于复现随机位置。蜂群任务支持拖动，持有按钮期间不会切换输入资源。

## 4. 动作字段

每个动作都必须有 action，可选 label 最长 80 字符。其余字段如下：

| action | 必填字段 | 可选字段、范围与默认值 |
|---|---|---|
| move | x、y（整数） | duration 0–60000，默认 defaultMoveMs；easing |
| trace | type | 轨迹字段见 4.1；origin 默认 cursor；duration 默认 defaultTraceMs |
| click | 无 | button 为 left/right/middle，默认 left；count 1–3，默认 1；holdMs 10–2000，默认 clickHoldMs；target |
| down | 无 | button 默认 left；必须和 up 配对 |
| up | 无 | button 默认 left |
| drag | to: [x,y] | from 默认当前位置；duration 0–60000，默认 defaultDragMs；button 默认 left；easing |
| scroll | dx、dy 至少一个 | dx/dy 为 -100 到 100，正 dy 向上、正 dx 向右；target |
| wait | 无 | ms 0–600000，默认 defaultWaitMs |
| keyDown | key | 无 |
| keyUp | key | 无 |
| keyPress | key | holdMs 10–60000，默认 clickHoldMs |

scroll 每格对应 120 个滚轮单位。move 的 duration 为 0 时是瞬移；animations.enabled 开启时仍会显示瞬移的收缩和展开动画。

键名支持 KeyA、ControlLeft、Enter 等物理名称，也支持 A、0、Ctrl、Shift、Alt、Win、Esc 别名。组合键应按 keyDown 顺序按下，再按相反顺序 keyUp。

元素目标格式为 { by, value, window }。automationId 和 name 使用 UIA，selector 使用 CDP；window 只对 UIA 生效。

target 的 by 必须是 automationId、name 或 selector；value 长度为 1–200。window 是可选的窗口标题片段，长度为 1–200。

## 4.1 轨迹 trace

trace 把光标沿一条数学路径移动。坐标使用物理像素，y 轴向上；所有数值字段都可以写小数，渲染时会四舍五入。

原点由 origin 决定：cursor（默认，动作开始时的光标位置）、screenCenter（虚拟屏幕中心）、primaryCenter（主屏中心）或 point（配合 originX/originY）。offsetX/offsetY 在所有原点上叠加；chain 续接时用 anchor: "previous" 从上一段终点开始（默认是 "origin"，各段独占步骤原点）。

| type | 路径 | 主要字段 |
|---|---|---|
| points | 折线，可平滑 | points[{x,y}]、closed、smooth: none/catmull、tension 0–1 |
| bezier | 三次贝塞尔 | p0、p1、p2、p3 |
| quadratic | 二次贝塞尔 | p0、p1、p2（相对原点） |
| circle | 圆 | radius；startAngle |
| ellipse | 椭圆 | rx、ry、rotation；startAngle |
| arc | 圆弧 | radius、startAngle、sweep（带符号，≤360）、clockwise |
| wave | 正弦波 | amplitude、wavelength、length、phase、decay、axis: x/y |
| spiral | 螺旋 | spiralKind: archimedean/log、turns 或 startRadius + endRadius |
| lissajous | 李萨如曲线 | ampX、ampY、freqX、freqY；闭合取最小公倍数 |
| rose | 玫瑰线 | radius、k、startAngle |
| function | 自定义函数 | form: yOfX/parametric/polar、expr/xExpr+yExpr/rExpr、定义域、vars、fit |
| chain | 依次播放子轨迹 | parts[]，每段必须写 duration；总时长等于各段相加 |

公共字段：duration、easing（整条轨迹的进度曲线）、repeat 1–1000、reverse、pace: time/arcLength、segments 2–4096（采样精度，默认 256）、samples 2–1000（注入点数量，默认按 16ms 一个）、inject（别名 payload）: sampled/final/none、angleUnit: degrees/radians、approach（auto 250ms / teleport / 毫秒数）、approachEasing、window、onInvalid: error/skip。

function 的表达式支持 + - * / % ^、比较与逻辑、三元 ?:、sin/cos/tan/asin/acos/atan/atan2/sinh/cosh/tanh/exp/log/ln/log2/log10/sqrt/abs/pow/min/max/mod/floor/ceil/round/sign/clamp/lerp/smoothstep 和常量 pi/e/tau。自变量：yOfX 用 x，parametric 用 t，polar 用 theta（弧度；thetaMin/thetaMax 默认 0..2π）；vars 里的名字同样可引用。

单位与屏幕：数学坐标以原点为准、y 轴向上，换算到屏幕时翻转 y。显式 scaleX/scaleY 直接缩放；fit: true 时按 fitWidth×fitHeight（默认 480×320）等比缩小并居中（只缩不放），fitPadding 控制边距；包围盒用 Tukey 围栏计算，极点附近的离群采样不参与缩放。结果超出虚拟屏幕（±1px 容差）会报错；onInvalid: "skip" 会跳过函数无定义的采样点（例如 sqrt(x) 的 x<0），全部无效仍报错。函数轨迹会自动识别 1/x、tan(x) 这类垂直渐近线并在极点处断开，不会画出假竖线。

chain 的每段沿用同一套字段，但不能再嵌套 chain、不能给单段设 repeat；段内 origin 先按自身规则解析，再由 anchor 平移到上一段终点。

注入与上限：sampled 每 16ms 注入一次真实移动（落在段末），final 只在每圈结束注入一次，none 完全不注入真实移动、只做视觉。注入次数超过 599 次会报错，可减少 repeat/duration/segments，或改用 inject: "final"。

固定窗口：trace.window 写目标窗口标题片段时，注入的移动会先 ScreenToClient 再投递 WM_MOUSEMOVE，避免窗口移动导致轨迹偏移；窗口不存在会报错。wm 与 uia 后端支持，cdp 后端不支持坐标轨迹（校验阶段即拒绝）。

示例见 samples/trace-circles.json、trace-bezier.json、trace-function.json、trace-chain.json。

## 5. 多鼠标 mice

    {
      "version": 1,
      "options": { "colorSeed": 1234 },
      "mice": [
        { "id": "left", "start": [100, 200], "steps": [{"action":"move","x":300,"y":200},{"action":"click"}] },
        { "id": "right", "start": [1000, 500], "steps": [{"action":"move","x":800,"y":500},{"action":"click"}] }
      ]
    }

每项必须有唯一 id 和 steps，可选 start。id 长度为 1–32，只能使用字母、数字、下划线和短横线；start 是 [x,y] 物理像素坐标。

轨道 options 可覆盖：speed、backend、easing、trail、trailMs、rippleMs、scale、opacity、colorSeed、cursor、clickHoldMs、doubleClickIntervalMs、cdpPort、cdpUrl、keyboardWindow、showKeys、keyOverlay、autoMouse、animations、automationNotice、defaultMoveMs、defaultTraceMs、defaultWaitMs、defaultDragMs。userActivity、avoidUserCursor、conflictRadius、conflictTimeoutMs、stopOnError 和 swarm 只在根 options 配置。

tasks 的每项必须包含唯一 id、工作点 at 和 steps，可选 options。at 是 [x,y]，也是鼠标飞入后开始执行任务的位置。输入资源按 FIFO 仲裁；持有键或鼠标按钮期间不会切换资源。

## 6. 命令行覆盖

    gsim-cpp validate <脚本.json>
    gsim-cpp run <脚本.json> [选项]
    gsim-cpp backends
    gsim-cpp licenses
    gsim-cpp defaults show
    gsim-cpp defaults builtin
    gsim-cpp defaults path
    gsim-cpp defaults import <配置文件>
    gsim-cpp defaults reset

命令行覆盖优先于 JSON，并同步应用到多鼠标轨道。

| 参数 | 取值 | 作用 |
|---|---|---|
| --dry-run | 无 | 只生成执行计划，不注入输入 |
| --no-render | 无 | 不创建虚拟鼠标、按键和自动化提示覆盖窗口 |
| --backend | auto/wm/uia/cdp/physical | 覆盖 backend；physical 仍会被拒绝 |
| --speed | 0.1–10 | 覆盖 speed |
| --scale | 0.5–3 | 覆盖 scale |
| --opacity | 0–1 | 覆盖 opacity |
| --user-activity | ignore/pause/cancel | 覆盖真实用户输入策略 |
| --cdp-port | 1–65535 | 覆盖 cdpPort |
| --no-trail | 无 | 关闭拖尾 |
| --no-halo | 无 | 关闭光标光晕 |
| --no-automation-notice | 无 | 关闭四边色条和顶部提示 |
| --snapshot | BMP 文件路径 | 保存时间轴中间帧，不执行输入 |
| --profile | 无 | 输出帧数、提交次数和平均绘制耗时 |
| --cancel-after | 毫秒 | 测试用定时取消参数 |
| --allow-physical | 无 | 已废弃，不能解除 physical 禁止 |
| -h / --help | 无 | 显示帮助 |

## 7. 退出码、取消与默认文件

退出码：0 成功，2 脚本无效，3 执行失败，4 环境或后端不可用，130 用户取消。Ctrl+C 会释放仍按下的键；拖动和按键脚本应写出成对的 down/up。

源码中的默认模板位于 `config/defaults.json`，并在构建时嵌入 EXE。`defaults builtin` 显示内嵌原值；`defaults import <配置文件>` 校验后把覆盖文件写入 `%LOCALAPPDATA%\GSimmouse\defaults.json`；`defaults show` 显示内嵌值与用户覆盖深合并后的配置；`defaults reset` 删除用户覆盖，无覆盖时也可执行。`licenses` 显示内嵌字体的完整版权和许可。

例如，将以下内容保存为 `my-defaults.json`，执行 `gsim-cpp defaults import my-defaults.json`，即可让当前用户的默认移动时长变为 300 毫秒，并关闭自动化提示：

```json
{
  "options": {
    "defaultMoveMs": 300,
    "automationNotice": { "enabled": false }
  }
}
```

覆盖文件必须只包含一个 `options` 对象，其中字段与根级 `options` 的 Schema 一致，可以只填写需要修改的字段。导入会替换上一份用户覆盖，未填写的字段恢复使用内嵌值；非法导入返回 2 并保留原覆盖。`defaults path` 显示实际保存位置；用户覆盖损坏时会显示错误，可用 `defaults reset` 恢复。配置优先级为内嵌默认值、用户覆盖、脚本根级 `options`、轨道或任务局部 `options`，再由命令行覆盖。`defaults show` 仅展示前两层的合并结果。生产脚本建议显式固定 `colorSeed`、后端、动作时长和提示层配置，以获得可重复结果。

## 8. 实时模式（live）

`live` 用于逐条下发动作并立即执行：stdin 每行一个 JSON 帧，stdout 每行一个 JSON 应答，动作按到达顺序串行排队，不会重叠。

```powershell
build\gsim-cpp.exe live --backend uia --live-idle-timeout 30000
```

最小交互（每行一段输入）：

```json
{"id":1,"op":"command","step":{"action":"move","x":420,"y":300,"duration":600}}
{"id":2,"op":"command","step":{"action":"click","target":{"by":"automationId","value":"submit"},"window":"登录"}}
{"id":3,"op":"probe","target":{"by":"name","value":"关闭"}}
{"id":4,"op":"status"}
{"id":5,"op":"shutdown"}
```

要点：

- `step` 与脚本 `steps[]` 的写法完全一致，直接复用同一份 Schema 与默认值。
- `await` 控制 ack 时机：`input`（默认，动作完成）、`visual`（视觉结束即回，适合衔接瞬态界面）、`none`（排队即回）。
- `after` / `at` 用于错开时机：前者相对上一条命令结束，后者是会话内绝对毫秒。
- 用户活动策略固定为 `ignore`；`--live-idle-timeout` 到期自动退出，`{"op":"shutdown"}` 优雅收尾，`{"op":"shutdown","force":true}` 立即退出。
- 目标在命令开始执行时才解析并缓存；`--live-target-wait`、`--live-target-timeout`、`--live-no-target-cache` 控制定位行为。
- 协议细节、错误码与客户端示例见 [live-mode.md](live-mode.md)。

实时模式与 `run` 共用渲染、键盘覆盖层、自动化提示层与后端；`--no-render` 可用于无窗口环境。
