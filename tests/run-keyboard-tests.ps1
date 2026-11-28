$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
Push-Location $root
try {
    & pwsh -File tests/keyboard-validation.ps1
    if ($LASTEXITCODE) { throw '键盘脚本校验失败' }
    $vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $vsPath=& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $vcvars=Join-Path $vsPath 'VC/Auxiliary/Build/vcvars64.bat'
    $command='call "'+$vcvars+'" >nul && cl /nologo /std:c++20 /EHsc /utf-8 /W4 /O2 /MT /DNOMINMAX /DUNICODE /D_UNICODE /Isrc /Ibuild /Fo:build\ tests\keyboard-test.cpp src\keyboard.cpp src\key_overlay.cpp src\script.cpp src\schema.cpp src\timeline.cpp src\win32.cpp src\backends.cpp /Fe:build\keyboard-test.exe /link user32.lib gdi32.lib ole32.lib oleaut32.lib advapi32.lib winhttp.lib'
    cmd /c $command
    if ($LASTEXITCODE) { throw '键盘测试编译失败' }
    & build/keyboard-test.exe "$root/build/gsim-cpp.exe"
    if ($LASTEXITCODE) { throw '键盘原生接收测试失败' }
} finally { Pop-Location }
