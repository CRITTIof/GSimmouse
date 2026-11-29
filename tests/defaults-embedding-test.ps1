param(
    [string]$Exe = (Join-Path $PSScriptRoot '..\build\gsim-cpp.exe')
)

$ErrorActionPreference = 'Stop'
$exePath = (Resolve-Path -LiteralPath $Exe).Path
$root = Join-Path ([IO.Path]::GetTempPath()) ('gsimmouse-defaults-' + [Guid]::NewGuid().ToString('N'))
$bin = Join-Path $root 'bin'
$localAppData = Join-Path $root '用户配置'
New-Item -ItemType Directory -Path $bin,$localAppData | Out-Null
Copy-Item -LiteralPath $exePath -Destination (Join-Path $bin 'gsim-cpp.exe')

$oldLocalAppData = $env:LOCALAPPDATA
$env:LOCALAPPDATA = $localAppData
try {
    Push-Location $bin
    try {
        $license = (& .\gsim-cpp.exe licenses) -join [Environment]::NewLine
        if ($LASTEXITCODE -ne 0 -or $license -notmatch 'SIL OPEN FONT LICENSE Version 1.1' -or
            $license -notmatch 'Copyright 2026 Rei Xinglan') { throw '单文件缺少字体许可' }
        & .\gsim-cpp.exe defaults reset | Out-Null
        if ($LASTEXITCODE -ne 0) { throw '首次运行时 defaults reset 应成功' }
        $builtin = (& .\gsim-cpp.exe defaults builtin) -join [Environment]::NewLine
        if ($LASTEXITCODE -ne 0 -or $builtin -notmatch '"defaultMoveMs"\s*:\s*400') {
            throw '单文件 EXE 未返回内嵌默认配置'
        }

        $path = (& .\gsim-cpp.exe defaults path) -join [Environment]::NewLine
        if ($LASTEXITCODE -ne 0 -or $path -notmatch 'GSimmouse[\\/]defaults\.json') {
            throw 'defaults path 未返回用户覆盖路径'
        }

        $override = Join-Path $root '覆盖.json'
        [IO.File]::WriteAllText(
            $override,
            '{"options":{"defaultMoveMs":123,"automationNotice":{"text":"测试覆盖"},"swarm":{"concurrency":1,"travelMs":123}}}',
            [Text.UTF8Encoding]::new($false))
        & .\gsim-cpp.exe defaults import $override | Out-Null
        if ($LASTEXITCODE -ne 0) { throw 'defaults import 失败' }

        $effective = (& .\gsim-cpp.exe defaults show) -join [Environment]::NewLine
        if ($LASTEXITCODE -ne 0 -or $effective -notmatch '"defaultMoveMs"\s*:\s*123' -or
            $effective -notmatch '"defaultWaitMs"\s*:\s*250' -or
            $effective -notmatch '"text"\s*:\s*"测试覆盖"') {
            throw '用户覆盖没有和内嵌配置正确合并'
        }

        $swarmScript = Join-Path $root '蜂群.json'
        [IO.File]::WriteAllText($swarmScript,
            '{"version":1,"options":{"swarm":{"enabled":true}},"tasks":[{"id":"a","at":[100,100],"steps":[{"action":"wait"}]}]}',
            [Text.UTF8Encoding]::new($false))
        $plan = (& .\gsim-cpp.exe run $swarmScript --dry-run --no-render) -join [Environment]::NewLine
        if ($LASTEXITCODE -ne 0 -or $plan -notmatch '并行上限 1\b') {
            throw '脚本的 swarm.enabled 覆盖丢失了用户并行上限默认值'
        }

        [IO.File]::WriteAllText($override, '{"options":{"defaultMoveMs":-1}}')
        & .\gsim-cpp.exe defaults import $override 2>$null | Out-Null
        if ($LASTEXITCODE -ne 2) { throw '非法覆盖应返回退出码 2' }
        $preserved = (& .\gsim-cpp.exe defaults show) -join [Environment]::NewLine
        if ($LASTEXITCODE -ne 0 -or $preserved -notmatch '"defaultMoveMs"\s*:\s*123') {
            throw '非法导入破坏了原有用户覆盖'
        }

        & .\gsim-cpp.exe defaults reset | Out-Null
        if ($LASTEXITCODE -ne 0) { throw 'defaults reset 失败' }
        $reset = (& .\gsim-cpp.exe defaults show) -join [Environment]::NewLine
        if ($reset -notmatch '"defaultMoveMs"\s*:\s*400' -or $reset -match '"测试覆盖"') {
            throw '重置后未恢复内嵌默认配置'
        }
    } finally {
        Pop-Location
    }
} finally {
    $env:LOCALAPPDATA = $oldLocalAppData
    Remove-Item -LiteralPath $root -Recurse -Force
}

Write-Host 'PASS embedded defaults, user override, import and reset'
