$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $root 'build/gsim-cpp.exe'
$cases = @(
    @{ Name='two tracks'; Valid=$true; Json='{"version":1,"mice":[{"id":"a","steps":[{"action":"wait","ms":10}]},{"id":"b","start":[-50,100],"steps":[{"action":"wait","ms":10}]}]}' },
    @{ Name='duplicate id'; Valid=$false; Json='{"version":1,"mice":[{"id":"a","steps":[{"action":"wait","ms":10}]},{"id":"a","steps":[{"action":"wait","ms":10}]}]}' },
    @{ Name='exclusive steps'; Valid=$false; Json='{"version":1,"steps":[{"action":"wait","ms":1}],"mice":[{"id":"a","steps":[{"action":"wait","ms":10}]}]}' },
    @{ Name='empty mice'; Valid=$false; Json='{"version":1,"mice":[]}' },
    @{ Name='inherited cdp rejects keyboardWindow'; Valid=$false; Json='{"version":1,"options":{"backend":"cdp"},"mice":[{"id":"a","options":{"keyboardWindow":"test"},"steps":[{"action":"keyPress","key":"A"}]}]}' },
    @{ Name='track backend override'; Valid=$true; Json='{"version":1,"options":{"backend":"cdp"},"mice":[{"id":"a","options":{"backend":"wm","keyboardWindow":"test"},"steps":[{"action":"keyPress","key":"A"}]}]}' },
    @{ Name='track key pairing'; Valid=$false; Json='{"version":1,"mice":[{"id":"a","steps":[{"action":"keyDown","key":"Ctrl"}]}]}' },
    @{ Name='global activity only'; Valid=$false; Json='{"version":1,"mice":[{"id":"a","options":{"userActivity":"pause"},"steps":[{"action":"wait","ms":1}]}]}' },
    @{ Name='timeout range'; Valid=$false; Json='{"version":1,"options":{"conflictTimeoutMs":0},"mice":[{"id":"a","steps":[{"action":"wait","ms":1}]}]}' },
    @{ Name='single compatibility'; Valid=$true; Json='{"version":1,"steps":[{"action":"wait","ms":1}]}' }
    @{ Name='duplicate mouse down'; Valid=$false; Json='{"version":1,"mice":[{"id":"a","steps":[{"action":"down"},{"action":"down"},{"action":"up"},{"action":"up"}]}]}' }
)
$path = Join-Path $root 'build/multi-validation.json'
foreach ($case in $cases) {
    [IO.File]::WriteAllText($path,$case.Json,[Text.UTF8Encoding]::new($false))
    $output = & $exe validate $path 2>&1
    $expected = if ($case.Valid) { 0 } else { 2 }
    if ($LASTEXITCODE -ne $expected) { throw "$($case.Name): expected $expected, got $LASTEXITCODE`n$output" }
    Write-Host "PASS $($case.Name)"
}
