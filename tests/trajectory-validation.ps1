$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $root 'build/gsim-cpp.exe'
$base = '{"version":1,"options":{"speed":1.0},"steps":['
$cases = @(
    @{ Name='circle'; Valid=$true; Json=$base+'{"action":"trace","type":"circle","radius":120}]}' },
    @{ Name='bezier'; Valid=$true; Json=$base+'{"action":"trace","type":"bezier","p0":{"x":-100,"y":50},"p1":{"x":-40,"y":-120},"p2":{"x":80,"y":120},"p3":{"x":160,"y":-40}}]}' },
    @{ Name='function sin'; Valid=$true; Json=$base+'{"action":"trace","type":"function","form":"yOfX","expr":"sin(x)","xMin":-6,"xMax":6,"fit":true}]}' },
    @{ Name='function polar'; Valid=$true; Json=$base+'{"action":"trace","type":"function","form":"polar","rExpr":"100*cos(3*theta)","thetaMax":6.2832,"fit":true}]}' },
    @{ Name='function vars'; Valid=$true; Json=$base+'{"action":"trace","type":"function","form":"yOfX","expr":"a*x^2","xMin":-1,"xMax":1,"vars":{"a":2}}]}' },
    @{ Name='points catmull'; Valid=$true; Json=$base+'{"action":"trace","type":"points","smooth":"catmull","closed":true,"points":[{"x":-50,"y":0},{"x":0,"y":-60},{"x":50,"y":20}]}]}' },
    @{ Name='chain'; Valid=$true; Json=$base+'{"action":"trace","type":"chain","parts":[{"type":"circle","radius":40,"duration":300},{"type":"wave","amplitude":20,"wavelength":40,"length":80,"duration":300}]}]}' },
    @{ Name='fixed window'; Valid=$true; Json=$base+'{"action":"trace","type":"circle","radius":80,"window":"notepad"}]}' },
    @{ Name='unknown variable'; Valid=$false; Json=$base+'{"action":"trace","type":"function","form":"yOfX","expr":"k*x","xMin":-1,"xMax":1}]}' },
    @{ Name='bad grammar'; Valid=$false; Json=$base+'{"action":"trace","type":"function","form":"yOfX","expr":"x +","xMin":-1,"xMax":1}]}' },
    @{ Name='bad arity'; Valid=$false; Json=$base+'{"action":"trace","type":"function","form":"yOfX","expr":"atan2(x)","xMin":-1,"xMax":1}]}' },
    @{ Name='all invalid'; Valid=$false; Json=$base+'{"action":"trace","type":"function","form":"yOfX","expr":"sqrt(0-1)","xMin":-1,"xMax":1}]}' },
    @{ Name='chain part duration'; Valid=$false; Json=$base+'{"action":"trace","type":"chain","parts":[{"type":"circle","radius":40}]}]}' },
    @{ Name='chain step duration'; Valid=$false; Json=$base+'{"action":"trace","type":"chain","duration":500,"parts":[{"type":"circle","radius":40,"duration":300}]}]}' },
    @{ Name='chain nested'; Valid=$false; Json=$base+'{"action":"trace","type":"chain","parts":[{"type":"chain","parts":[{"type":"circle","radius":40,"duration":300}],"duration":300}]}]}' },
    @{ Name='radius zero'; Valid=$false; Json=$base+'{"action":"trace","type":"circle","radius":0}]}' },
    @{ Name='off screen'; Valid=$false; Json=$base+'{"action":"trace","type":"circle","radius":5000}]}' },
    @{ Name='too many injections'; Valid=$false; Json=$base+'{"action":"trace","type":"circle","radius":40,"duration":20000}]}' },
    @{ Name='cdp rejects trace'; Valid=$false; Json='{"version":1,"options":{"backend":"cdp"},"steps":[{"action":"trace","type":"circle","radius":40}]}' },
    @{ Name='unknown field'; Valid=$false; Json=$base+'{"action":"trace","type":"circle","radius":40,"bogus":1}]}' }
)
$path = Join-Path $root 'build/trajectory-validation.json'
foreach ($case in $cases) {
    [IO.File]::WriteAllText($path,$case.Json,[Text.UTF8Encoding]::new($false))
    $output = & $exe validate $path 2>&1
    $expected = if ($case.Valid) { 0 } else { 2 }
    if ($LASTEXITCODE -ne $expected) { throw "$($case.Name): expected $expected, got $LASTEXITCODE`n$output" }
    Write-Host "PASS $($case.Name)"
}

# 轨迹样例会进入演练计划并显示“轨迹”摘要。
$output = & $exe run (Join-Path $root 'samples/trace-circles.json') --dry-run 2>&1
if ($LASTEXITCODE -ne 0 -or ($output -join "`n") -notmatch '轨迹') { throw "dry-run 未输出轨迹摘要：$output" }
Write-Host "PASS dry-run trace summary"
