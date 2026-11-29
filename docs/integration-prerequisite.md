# 将 GSimmouse 作为鼠标键盘操控前置

GSimmouse 适合作为上层自动化系统的输入前置：上层程序负责决策、目标识别和任务编排，GSimmouse 负责把结构化动作转换为窗口消息、UI Automation 或 CDP 输入，并提供可视化反馈。

## 推荐流程

1. 上层程序生成 JSON 脚本。
2. 调用 `gsim-cpp.exe validate <script>`。
3. 校验成功后调用 `gsim-cpp.exe run <script>`。
4. 读取退出码和标准错误。
5. 取消时发送 Ctrl+C，程序会尝试释放仍按下的键和鼠标按钮。

## 后端选择

- `wm`：普通桌面窗口。
- `uia`：Windows UI Automation 控件。
- `cdp`：浏览器调试端口和网页元素。
- `physical`：始终拒绝，避免控制真实系统光标。

## C++ 集成

```powershell
pwsh build.ps1
cmake -S . -B build/cmake
cmake --build build/cmake --config Release
cmake --install build/cmake --config Release --prefix dist/install
```

依赖方可以包含 `include/gsimmouse/version.h`，也可以把 CLI 作为独立子进程运行，从而隔离窗口、输入后端和取消生命周期。

## 生产建议

- 显式指定 `backend`、动作时长和 `colorSeed`。
- 坐标使用虚拟屏幕物理像素，副屏可能有负坐标。
- 网页目标使用 `target.by: selector` 和 `cdp`。
- 桌面控件使用 `target.by: automationId` 或 `name` 和 `uia`。
- 非零退出码应记录并诊断，无法确认输入是否送达时不要盲目重试。

退出码：`0` 完成，`2` 脚本无效，`3` 执行失败，`4` 环境错误，`130` 用户取消。
