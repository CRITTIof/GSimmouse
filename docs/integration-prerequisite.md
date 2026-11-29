# 将 GSimmouse 集成为鼠标键盘操控前置

本文面向把 GSimmouse 接入桌面自动化、测试框架或 Agent 的开发者。集成方负责识别目标、生成任务和决定何时重试；GSimmouse 负责校验结构化动作、绘制可视化反馈，并向目标窗口投递输入。

## 1. 集成形态

推荐将 gsim-cpp.exe 作为子进程运行。这样可以把输入后端、窗口句柄、取消状态和错误码隔离在独立进程中，同时避免集成方复制输入实现。若要作为 CMake 工程的一部分构建，可使用仓库提供的 CMake 配置；稳定的外部入口是 CLI 与 JSON 协议，include 下的头文件主要用于版本信息，不应依赖 src 内部实现细节。

## 2. 标准调用生命周期

1. 上层生成 JSON 文件，使用明确的 version、backend、动作时长和目标定位方式。
2. 调用 gsim-cpp.exe validate script.json。校验通过后再执行。
3. 使用 run script.json 启动动作，按需添加 --no-render、--dry-run 或 --profile。
4. 收集标准输出、标准错误、退出码和脚本版本，关联到上层任务记录。
5. 任务取消时向子进程发送 Ctrl+C 或 CTRL_BREAK；等待其退出并确认释放动作完成。

PowerShell 示例：

    $p = Start-Process -FilePath .\\gsim-cpp.exe -ArgumentList validate,.\\job.json -NoNewWindow -Wait -PassThru
    if ($p.ExitCode -ne 0) { throw '脚本校验失败' }
    & .\\gsim-cpp.exe run .\\job.json --profile
    if ($LASTEXITCODE -ne 0) { throw '执行失败' }

生产环境应使用进程 API 传递参数数组，不要拼接未转义的命令行字符串。输出应按 UTF-8 解码；中文 label 和错误信息依赖正确的编码处理。

## 3. 脚本契约

根对象包含 version: 1，并使用 steps、mice、tasks 之一。根 options 设置公共后端和外观；多鼠标或蜂群条目的 options 覆盖局部配置；动作字段覆盖对应默认值。完整字段、默认值和范围见使用手册中的配置表。

坐标采用 Windows 虚拟屏幕物理像素。副屏位于主屏左侧或上方时坐标可能为负；调用方应使用当前显示器布局，不要假定坐标从 (0,0) 开始。窗口重排或分辨率变化后，应重新计算目标点。

## 4. 选择输入后端

| 后端 | 适用场景 | 选择注意 |
|---|---|---|
| auto | 让程序依据脚本和目标选择后端 | 上线验证前检查 validate 输出和实际目标支持情况 |
| wm | 普通桌面窗口消息输入 | 适合坐标驱动的传统桌面控件；消息注入不等同物理鼠标 |
| uia | Windows UI Automation | 适合按 AutomationId 或 Name 查找的控件；可用 target.window 限制标题 |
| cdp | Chromium 浏览器调试协议 | 浏览器须启动 remote debugging；selector 使用 CSS，cdpPort/cdpUrl 用于选择端口和标签 |
| physical | 协议保留值 | 当前始终拒绝真实系统输入，不可用于生产操作 |

先运行 gsim-cpp backends 查看当前机器信息。不要仅依据后端创建成功就认定业务动作有效，仍需验证目标窗口是否收到该类消息。

## 5. 目标定位与输入语义

坐标动作如 move、click、drag 适用于已知布局。可定位控件时优先使用元素目标：UIA 的 automationId/name，或 CDP 的 selector。元素目标尽量使用稳定标识，不要用易变化的屏幕文案作为唯一键。

键盘输入通常发送到当前命中窗口的焦点控件；wm/uia 场景可用 keyboardWindow 指定标题片段。浏览器脚本应选用 cdp 并配置 cdpPort；多标签时设置 cdpUrl 限定页面。部署前用最小脚本分别验证键盘焦点、鼠标坐标和元素定位。

## 6. 多鼠标与蜂群

显式 mice 适合并行展示多条轨迹。各轨道拥有独立视觉状态，但输入资源按 FIFO 协调；持键或持鼠标按钮时不会切换，避免 drag 中途把输入交给另一轨道。上层应把依赖严格顺序的操作放在同一轨道。

autoMouse 适合单个逻辑动作的自动分流：声明 spawn 后由最近的可用组内鼠标执行移动，并受 maxCount/overflow 限制。蜂群 tasks 面向大量独立工作项；每个任务的鼠标从屏幕边缘进入、完成一项工作后离场，concurrency 限制并行度。蜂群与 autoMouse 互斥，不要把依赖前序任务结果的步骤拆成独立蜂群任务。

高并发会增加覆盖层绘制与后端输入排队。应先用较低 concurrency 测量目标应用响应，再逐步提高；任务数量大时将动作拆分为有界批次，并监控 --profile 输出。

## 7. 取消、失败与重试

退出码定义：0 成功；2 脚本 JSON、Schema 或语义错误；3 执行或注入失败；4 环境或后端初始化失败；130 用户取消。保留 stdout、stderr 和退出码，避免只记录“失败”。

Ctrl+C 会请求取消并释放已按下的键。脚本本身应使用成对的 keyDown/keyUp、down/up；不要在按住状态下依赖进程强杀完成清理。上层应设置合理超时：超时后先请求优雅取消，宽限期后再按应用自己的进程管理策略处理。

自动重试具有副作用风险。例如 click 可能已送达而进程只在后续步骤失败。只有当动作可幂等、目标状态可重新读取或明确知道失败发生在输入前时才重试。最好为每个上层任务分配关联 ID，并在 label 中写入简短步骤名称，便于诊断。

## 8. 渲染与自动化提示

默认显示虚拟鼠标、自动化提示层和需要时的按键提示。无人值守或远程桌面部署可用 --no-render 关闭窗口；此时 showKeys 也不会产生可见窗口。--no-automation-notice 只关闭提示层。调试阶段建议保留提示，以确认执行范围。

## 9. 构建与部署

开发构建：

    pwsh build.ps1

若以 CMake 集成：

    cmake -S . -B build/cmake
    cmake --build build/cmake --config Release
    cmake --install build/cmake --config Release --prefix dist/install

发布部署只需要 `gsim-cpp.exe`，默认配置、Schema、字体、字体许可和光标资源均已内嵌。需要修改当前用户默认值时，用 `defaults import <文件>` 写入 `%LOCALAPPDATA%\GSimmouse\defaults.json` 覆盖层，`defaults reset` 可恢复内嵌值。该覆盖对同一用户运行的所有副本生效，宿主需要固定行为时应在脚本中显式填写配置。`licenses` 可查看字体许可。部署后执行 `validate` 和 `backends` 冒烟检查。对 CDP 后端，还需由宿主应用负责启动带 remote debugging 的浏览器并保护调试端口；不要将调试端口暴露到不受信任网络。

## 10. 推荐生产检查

- 固定脚本版本与 colorSeed，显式配置后端和关键时长。
- 先 validate，再 run；记录脚本摘要、进程退出码和诊断输出。
- 为每类目标应用保存短小的冒烟脚本，验证焦点、定位和坐标映射。
- 生产环境限制蜂群 concurrency，并根据目标程序吞吐调整。
- 输入结果不明确时先读取目标状态再决定是否重试。
- 保留 Ctrl+C 取消通道，避免粗暴终止造成按键或按钮停留。
