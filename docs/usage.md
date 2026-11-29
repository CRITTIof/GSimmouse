# GSimmouse 使用说明

## 运行方式

```powershell
pwsh build.ps1
build\gsim-cpp.exe validate samples\hello.json
build\gsim-cpp.exe run samples\hello.json
```

程序只绘制虚拟鼠标并向目标窗口投递自动化消息，不移动真实系统光标。`physical` 后端始终拒绝执行真实系统光标操作。

## 最小脚本

```json
{
  "version": 1,
  "steps": [
    { "action": "move", "x": 800, "y": 450 },
    { "action": "click" },
    { "action": "wait" }
  ]
}
```

`move`、`drag` 和 `wait` 可以省略时间参数，使用内置默认值。

## 自动化提示

默认显示屏幕四边透明度渐变色条和顶部文字。`automationNotice.width` 是上下左右统一的色条宽度。可设置 `enabled:false` 或使用 `--no-automation-notice` 关闭。

## 按键提示

`options.keyOverlay.fontSize` 控制键帽字号，`options.keyOverlay.backgroundOpacity` 控制键帽背景透明度。

## 默认配置

默认值位于 `config/defaults.json`，可使用 `build\gsim-cpp.exe defaults show` 查看。修改文件后重新运行即可生效。
