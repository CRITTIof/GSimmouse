param([string]$Exe = "$PSScriptRoot/../build/gsim-cpp.exe")
$ErrorActionPreference = 'Stop'
$temp = Join-Path ([IO.Path]::GetTempPath()) ('gsim-keyboard-' + [guid]::NewGuid())
New-Item -ItemType Directory $temp | Out-Null
try {
    $cases = @(
        @{ Name='组合键'; Code=0; Steps=@(@{action='keyDown';key='ControlLeft'},@{action='keyPress';key='KeyC';holdMs=250},@{action='keyUp';key='ControlLeft'}) },
        @{ Name='别名配对'; Code=0; Steps=@(@{action='keyDown';key='Ctrl'},@{action='keyUp';key='ControlLeft'}) },
        @{ Name='缺少抬键'; Code=2; Steps=@(@{action='keyDown';key='KeyA'}) },
        @{ Name='孤立抬键'; Code=2; Steps=@(@{action='keyUp';key='KeyA'}) },
        @{ Name='重复按下'; Code=2; Steps=@(@{action='keyDown';key='A'},@{action='keyDown';key='KeyA'},@{action='keyUp';key='A'}) },
        @{ Name='按住时再次敲击'; Code=2; Steps=@(@{action='keyDown';key='A'},@{action='keyPress';key='A'},@{action='keyUp';key='A'}) },
        @{ Name='未知键'; Code=2; Steps=@(@{action='keyPress';key='UnknownKey'}) },
        @{ Name='越界时长'; Code=2; Steps=@(@{action='keyPress';key='A';holdMs=60001}) },
        @{ Name='左右修饰键'; Code=0; Steps=@(@{action='keyDown';key='ShiftLeft'},@{action='keyDown';key='ShiftRight'},@{action='keyUp';key='ShiftLeft'},@{action='keyUp';key='ShiftRight'}) }
    )
    foreach ($case in $cases) {
        $path = Join-Path $temp 'test.json'
        @{version=1;steps=$case.Steps} | ConvertTo-Json -Depth 8 | Set-Content $path -Encoding utf8
        $output = & $Exe validate $path 2>&1
        if ($LASTEXITCODE -ne $case.Code) { throw "$($case.Name)：预期 $($case.Code)，实际 $LASTEXITCODE`n$output" }
        Write-Host "通过：$($case.Name)"
    }
} finally { Remove-Item -LiteralPath $temp -Recurse -Force }
