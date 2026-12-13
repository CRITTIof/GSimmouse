$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
Push-Location $root
try {
    $vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $vsPath=& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $vcvars=Join-Path $vsPath 'VC/Auxiliary/Build/vcvars64.bat'
    $testBuild=Join-Path $root 'build/tests/multi-mouse'
    New-Item -ItemType Directory -Path $testBuild -Force | Out-Null
    $command='call "'+$vcvars+'" >nul && cl /nologo /std:c++20 /EHsc /utf-8 /W4 /O2 /MT /DNOMINMAX /DUNICODE /D_UNICODE /Isrc /Ibuild /Fo:'+($testBuild+'\')+' tests\multi-mouse-test.cpp src\multi_mouse.cpp src\render.cpp src\key_overlay.cpp src\keyboard.cpp src\script.cpp src\colors.cpp src\schema.cpp src\timeline.cpp src\trace.cpp src\expr.cpp src\win32.cpp src\backends.cpp /Fe:'+($testBuild+'\multi-mouse-test.exe')+' /link d2d1.lib user32.lib gdi32.lib ole32.lib oleaut32.lib advapi32.lib winhttp.lib winmm.lib d3d11.lib dxgi.lib dcomp.lib'
    cmd /c $command
    if ($LASTEXITCODE) { throw '多鼠标测试编译失败' }
    & (Join-Path $testBuild 'multi-mouse-test.exe') "$root/build/gsim-cpp.exe"
    if ($LASTEXITCODE) { throw '多鼠标原生接收测试失败' }
} finally { Pop-Location }
