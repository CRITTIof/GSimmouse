<#
.SYNOPSIS
    构建 C++ 原型。

.DESCRIPTION
    默认静态链接 CRT（/MT），产物真正单文件、不依赖 VC 运行库；
    加 -DynamicCrt 则改用 /MD，用于对比体积下限。

.EXAMPLE
    pwsh build.ps1
    pwsh build.ps1 -DynamicCrt
#>
param(
    [switch]$DynamicCrt
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$build = Join-Path $root 'build'
New-Item -ItemType Directory -Path $build -Force | Out-Null

# 1. 把光标 SVG 内嵌成 C++ 字符串，保持与 assets/Mouse01.svg 单一来源。
$svgPath = Join-Path $root 'assets\Mouse01.svg'
$svg = [IO.File]::ReadAllText($svgPath, [Text.Encoding]::UTF8)
$escaped = $svg.Replace('\', '\\').Replace('"', '\"').Replace("`r", '').Replace("`n", '\n')
$include = "// 由 build.ps1 从 assets/Mouse01.svg 生成，勿手改。`r`nstatic const char kMouseSvg[] = `"$escaped`";`r`n"
[IO.File]::WriteAllText(
    (Join-Path $build 'mouse01_svg.inc'),
    $include,
    (New-Object Text.UTF8Encoding($false)))

# 1b. 把 JSON Schema 也内嵌，校验不依赖外部文件。
$schemaPath = Join-Path $root 'schema\script.schema.json'
$schemaText = [IO.File]::ReadAllText($schemaPath, [Text.Encoding]::UTF8)
$schemaLiterals = ($schemaText -split '\r?\n' | ForEach-Object {
    '"' + $_.Replace('\', '\\').Replace('"', '\"') + '\n"'
}) -join "`r`n"
$schemaInclude = "// 由 build.ps1 从 schema/script.schema.json 生成，勿手改。`r`nstatic const char kScriptSchema[] =`r`n$schemaLiterals;`r`n"
[IO.File]::WriteAllText(
    (Join-Path $build 'script_schema.inc'),
    $schemaInclude,
    (New-Object Text.UTF8Encoding($false)))

# 1c. 把默认配置内嵌；发布和运行不再依赖旁置 config 目录。
$defaultsPath = Join-Path $root 'config\defaults.json'
$defaultsText = [IO.File]::ReadAllText($defaultsPath, [Text.Encoding]::UTF8)
$null = $defaultsText | ConvertFrom-Json
$newline = [Environment]::NewLine
$defaultsInclude = '// 由 build.ps1 从 config/defaults.json 生成，勿手改。' + $newline +
    'static const char kEmbeddedDefaultsJson[] = R"GSIMDEFAULTS(' + $newline +
    $defaultsText + $newline + ')GSIMDEFAULTS";' + $newline
[IO.File]::WriteAllText(
    (Join-Path $build 'defaults_json.inc'),
    $defaultsInclude,
    (New-Object Text.UTF8Encoding($false)))

# 1d. 字体内嵌为二进制；运行时无需安装字体或访问网络。
$fontBytes = [IO.File]::ReadAllBytes((Join-Path $root 'assets/ReiconFont-Regular.ttf'))
$fontInclude = '// 由 build.ps1 从 ReiconFont v1.8.1 生成，勿手改。' + "`nstatic const unsigned char kReiconFont[] = {" +
    (($fontBytes | ForEach-Object { '0x{0:X2}' -f $_ }) -join ',') + '};'
[IO.File]::WriteAllText((Join-Path $build 'reicon_font.inc'), $fontInclude, [Text.UTF8Encoding]::new($false))
$licenseText = [IO.File]::ReadAllText((Join-Path $root 'assets/ReiconFont-LICENSE.txt'), [Text.Encoding]::UTF8)
$licenseInclude = 'static const char kReiconLicense[] = R"GSIMLICENSE(' + $newline +
    $licenseText + $newline + ')GSIMLICENSE";' + $newline
[IO.File]::WriteAllText((Join-Path $build 'reicon_license.inc'), $licenseInclude, [Text.UTF8Encoding]::new($false))

# 2. 定位 MSVC 环境。
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) {
    throw "找不到 vswhere：$vswhere"
}
$vsPath = & $vswhere -latest -products * `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -property installationPath
if (-not $vsPath) {
    throw '找不到 Visual Studio / Build Tools 的 C++ 工具链'
}
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) {
    throw "找不到 vcvars64.bat：$vcvars"
}

# 3. 编译。
$runtime = if ($DynamicCrt) { '/MD' } else { '/MT' }
$sources = @('src\main.cpp', 'src\render.cpp', 'src\timeline.cpp', 'src\win32.cpp', 'src\script.cpp', 'src\colors.cpp', 'src\schema.cpp', 'src\backends.cpp', 'src\keyboard.cpp', 'src\key_overlay.cpp', 'src\multi_mouse.cpp', 'src\live.cpp', 'src\trace.cpp', 'src\expr.cpp')
$flags = @(
    '/nologo', '/std:c++20', '/EHsc', '/utf-8', '/W4', '/O2', $runtime,
    '/DNDEBUG', '/DNOMINMAX', '/DUNICODE', '/D_UNICODE',
    '/Ibuild', '/Fo:build\'
)
$link = @(
    '/link', 'd2d1.lib', 'user32.lib', 'gdi32.lib', 'ole32.lib', 'oleaut32.lib', 'advapi32.lib', 'winhttp.lib', 'winmm.lib', 'windowscodecs.lib', 'd3d11.lib', 'dxgi.lib', 'dcomp.lib',
    '/OPT:REF', '/OPT:ICF', '/INCREMENTAL:NO',
    "/OUT:$build\gsim-cpp.exe"
)

$command = 'call "' + $vcvars + '" >nul && cl ' + ($flags -join ' ') + ' ' +
    ($sources -join ' ') + ' ' + ($link -join ' ')
cmd /c $command
if ($LASTEXITCODE -ne 0) {
    throw "编译失败：$LASTEXITCODE"
}

$exe = Join-Path $build 'gsim-cpp.exe'
$size = (Get-Item $exe).Length
Write-Host ("== 完成：{0}（{1:N0} 字节，{2:N1} KB）" -f $exe, $size, ($size / 1KB)) -ForegroundColor Green
