<#
.SYNOPSIS
    构建 GSimmouse 单文件发布目录。
#>
param(
    [string]$Output = "dist",
    [switch]$DynamicCrt
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$version = (Get-Content (Join-Path $root 'VERSION') -Raw).Trim()
if ($version -notmatch '^\d+\.\d+\.\d+([-.][0-9A-Za-z.-]+)?$') { throw "VERSION 格式无效：$version" }
& pwsh (Join-Path $root 'build.ps1') $(if ($DynamicCrt) { '-DynamicCrt' })
if ($LASTEXITCODE) { throw "构建失败：$LASTEXITCODE" }
$exeSource = Join-Path $root 'build/gsim-cpp.exe'
if (!(Test-Path $exeSource) -or (Get-Item $exeSource).Length -lt 100000) { throw '构建产物完整性检查失败：gsim-cpp.exe' }
$destination = Join-Path $root $Output
if (Test-Path $destination) { Remove-Item -LiteralPath $destination -Recurse -Force }
New-Item -ItemType Directory -Path $destination | Out-Null
Copy-Item $exeSource (Join-Path $destination 'gsim-cpp.exe')
Write-Host "== 单文件发布包已生成：$destination（版本 $version）" -ForegroundColor Green
