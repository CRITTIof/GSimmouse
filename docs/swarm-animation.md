# 鼠标动画与蜂群模式

## 动画

根、鼠标轨或任务的 `options.animations` 支持：

```json
"animations": { "enabled": true, "fadeMs": 180, "teleportMs": 240 }
```

默认关闭；两个时长范围均为0–2000毫秒，受倍速缩放。按字段继承，子项可以单独关闭。出现时渐显、卸载时渐隐；显式 `move.duration=0` 在原位置缩小渐隐、目标位置放大渐显。输入立即到达目标，不等待动画。残影不发送输入、不显示点击波纹、不连接瞬移轨迹。持续移动途中可能仍看见上一次瞬移的原点残影。

按住鼠标按钮或键盘键时，零时间移动直接显示目标，避免拖动分身。自动鼠标组的卸载残影不算存活成员；同槽位只保留最近一次卸载残影。动画结束后隐藏窗口，渲染窗口数量有界。

```powershell
build\gsim-cpp.exe run samples\cursor-animation.json
```

## 蜂群任务

根 `steps`、`mice`、`tasks` 三选一。使用 `tasks` 必须启用蜂群，蜂群不能与自动鼠标组同时使用。

```json
{
  "version": 1,
  "options": {
    "animations": { "enabled": true },
    "swarm": { "enabled": true, "concurrency": 12, "travelMs": 600, "seed": 42 }
  },
  "tasks": [
    { "id": "first", "at": [400, 450], "steps": [
      { "action": "wait", "ms": 200 },
      { "action": "move", "x": 800, "y": 450, "duration": 600 }
    ] }
  ]
}
```

每个任务必填唯一 `id`、工作点 `at`、完整 `steps`。支持1–1000个任务、总步骤最多10000；`concurrency` 默认12，范围1–32；`travelMs` 是每段飞行时长，默认600，范围1–10000毫秒，受任务倍速缩放。根选项由任务继承；任务可覆盖外观、倍速和后端。根级用户活动与冲突设置对所有任务生效。

每只鼠标从虚拟桌面四条外边缘之一的随机位置飞到工作点，完成整个任务后飞向随机边缘退出。飞行不发送任何后端输入。每只鼠标只执行一个任务，退场结束后工作槽启动下一个任务并复用覆盖窗口。进场、等待输入资源、执行、退场及动画尾段都占并发名额。新任务同步解析目标和准备资源期间暂停逻辑时钟，避免压缩已按住输入的持续时间。关闭动画设置仍保留蜂群飞行。`seed` 可复现边缘和位置；省略时随机生成并打印种子，实际冲突可能改变并行时序。

## 拖动与取消

`drag` 和 `down` → `move` → `up` 均在同一任务、同一鼠标内执行。每个任务独立检查鼠标与键盘配对，不能跨任务按下与松开。鼠标按钮按住后固定最初接收窗口，跨窗口拖动及取消释放仍发给原接收窗口。最后一个输入动作完成后才开始飞出，不会在按住期间退场或切换任务。

同一 Windows GUI 线程或同一 CDP 页面沿用 FIFO 输入互斥，独立资源可以并行。等待资源仅冻结当前任务，保持拖动时长；持键时跨输入资源会报错并清理。取消或失败时先尝试释放活动任务的输入，再销毁覆盖层，待执行任务不启动。CDP 沿用原有元素目标能力，不新增坐标拖动。

## 展示与验证

```powershell
build\gsim-cpp.exe validate samples\swarm-demo.json
build\gsim-cpp.exe run samples\swarm-demo.json
build\gsim-cpp.exe run samples\swarm-demo.json --dry-run
build\gsim-cpp.exe run samples\swarm-demo.json --snapshot build\swarm.bmp
pwsh tests/swarm-validation.ps1
pwsh tests/run-multi-mouse-tests.ps1
```

示例包含80个纯移动和停留任务，12路并行，坐标按1920×1080桌面设计。快照和演练按无冲突名义排程，快照取全程中点，不发送输入；运行时输入资源冲突可能延长总时长。原生测试窗口覆盖蜂群跨窗口拖动、串行/并行、任务槽复用、飞行无输入及取消释放。
