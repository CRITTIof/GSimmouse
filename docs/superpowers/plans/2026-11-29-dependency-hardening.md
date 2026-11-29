# GSimmouse 依赖化完善实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task.

**Goal:** 将 GSimmouse 从独立命令行工具完善为可被其他 Windows C++20 项目稳定依赖的组件，覆盖调度、渲染、后端、脚本、测试、诊断和发布。

**Architecture:** 保持现有命令行入口和 JSON 脚本兼容；新增可复用的调度/诊断接口，继续禁止意外控制真实系统光标。运行时采用基于下一事件的等待策略，渲染采用脏帧与节流，后端统一报告可分类错误，构建和测试产物隔离。

**Tech Stack:** C++20、Win32、Direct2D、UI Automation、CDP、PowerShell 7、MSVC。

**Spec:** 用户提出的“完善以上10项”以及 `AGENTS.md` 项目约定。

## Global Constraints

- 保持 Windows C++20 命令行应用和现有 JSON 兼容。
- 不得意外移动真实系统光标；`physical` 后端继续明确受控。
- 输入动作顺序、取消释放、拖动资源固定和自动组/蜂群语义不能回归。
- 构建使用 `pwsh build.ps1`；文档使用简体中文。
- Schema 与生成资源必须通过脚本生成，不能手改 `build/`。

---

### Task 1: 调度与渲染性能

**Files:** `src/main.cpp`, `src/multi_mouse.cpp`, `src/render.*`, `tests/multi-mouse-test.cpp`, `docs/multi-mouse-design.md`

实现下一事件等待、统一脏帧判断、减少空闲唤醒，并保留动作派发前强制绘制。增加计数器或测试接口验证刷新节流不改变动作顺序。

### Task 2: 后端可靠性与错误分类

**Files:** `src/backends.*`, `src/main.cpp`, `src/multi_mouse.cpp`, `README.md`, `tests/`

为窗口失效、CDP 断开、输入可能已发送等情况提供稳定错误分类和清理报告；明确 physical 后端契约。

### Task 3: 脚本表达能力与校验

**Files:** `src/script.*`, `src/schema/schema.json`, `samples/`, `README.md`, `docs/`

补充任务优先级、蜂群失败策略、每轨按键窗口控制、轨迹和波纹配置等依赖场景需要的可选配置，并保持旧脚本可用。

### Task 4: 测试工程化与异常覆盖

**Files:** `tests/*.ps1`, `tests/*.cpp`, `build.ps1`, `README.md`

隔离测试编译输出，避免并行链接争用；补充取消、目标失效、最大鼠标数、DPI、多显示器和蜂群阶段测试。

### Task 5: 诊断与可观测性

**Files:** `src/main.cpp`, `src/multi_mouse.*`, `src/render.*`, `README.md`, `docs/`

新增可选 `--profile`，输出帧率、绘制耗时、提交次数、输入等待和活动鼠标数量，不影响默认输出和退出码。

### Task 6: 依赖化发布

**Files:** `CMakeLists.txt` 或新增 `cmake/`, `build.ps1`, `include/`, `README.md`, `docs/`

提供可复用静态库/头文件边界、版本信息、发布目录和资源完整性检查；CLI 继续作为兼容入口。

### Task 7: 集成与回归

运行完整构建、全部验证脚本、代表性样例、取消测试、发布构建；检查 ABI/配置兼容、文档、AOCI 和 git 状态，提交最终变更。

## 实施记录

- [x] 下一动作/下一帧动态等待与单轨、多轨脏帧节流。
- [x] 后端错误分类、CDP断开识别、可能已发送状态和 physical 永久拒绝。
- [x] 可配置轨迹寿命与波纹寿命。
- [x] `--profile` 性能统计。
- [x] 测试输出隔离、版本头文件、CMake 静态库和发布脚本。
- [ ] CMake 实际构建验证：当前主机未安装 CMake，仅完成 CMakeLists 静态检查；需在依赖方构建机执行。
