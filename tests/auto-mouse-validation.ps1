$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
$exe=Join-Path $root 'build/gsim-cpp.exe'
$cases=@(
    @{Name='enabled group'; Config='{"enabled":true,"spawn":[100,200]}'; Valid=$true},
    @{Name='missing spawn'; Config='{"enabled":true}'; Valid=$false},
    @{Name='disabled'; Config='{"enabled":false}'; Valid=$true},
    @{Name='count zero'; Config='{"spawn":[0,0],"maxCount":0}'; Valid=$false},
    @{Name='count one'; Config='{"enabled":true,"spawn":[0,0],"maxCount":1}'; Valid=$true},
    @{Name='count too large'; Config='{"spawn":[0,0],"maxCount":17}'; Valid=$false},
    @{Name='unknown overflow'; Config='{"spawn":[0,0],"overflow":"random"}'; Valid=$false},
    @{Name='stop adding'; Config='{"enabled":true,"spawn":[-100,0],"overflow":"stopAdding"}'; Valid=$true}
)
foreach ($case in $cases) {
    $json='{"version":1,"options":{"autoMouse":'+$case.Config+'},"steps":[{"action":"move","x":200,"y":200,"duration":0}]}'
    $path=Join-Path $root 'build/auto-validation.json'
    [IO.File]::WriteAllText($path,$json,[Text.UTF8Encoding]::new($false))
    $output=& $exe validate $path 2>&1
    $expected=if($case.Valid){0}else{2}
    if($LASTEXITCODE -ne $expected){throw "$($case.Name): expected $expected, got $LASTEXITCODE`n$output"}
    Write-Host "PASS $($case.Name)"
}
$cases=@(
    @{Name='deep inherited config'; Valid=$true; Json='{"version":1,"options":{"autoMouse":{"enabled":true,"spawn":[0,0],"maxCount":2}},"mice":[{"id":"a","options":{"autoMouse":{"overflow":"stopAdding"}},"steps":[{"action":"move","x":1,"y":1}]},{"id":"b","options":{"autoMouse":{"enabled":false}},"steps":[{"action":"wait","ms":1}]}]}'},
    @{Name='child missing spawn'; Valid=$false; Json='{"version":1,"mice":[{"id":"a","options":{"autoMouse":{"enabled":true}},"steps":[{"action":"wait","ms":1}]}]}'},
    @{Name='fractional spawn'; Valid=$false; Json='{"version":1,"options":{"autoMouse":{"enabled":true,"spawn":[0.5,1]}},"steps":[{"action":"wait","ms":1}]}'},
    @{Name='unknown property'; Valid=$false; Json='{"version":1,"options":{"autoMouse":{"spwan":[0,1]}},"steps":[{"action":"wait","ms":1}]}'}
)
foreach($case in $cases) {
    [IO.File]::WriteAllText($path,$case.Json,[Text.UTF8Encoding]::new($false))
    $output=& $exe validate $path 2>&1
    $expected=if($case.Valid){0}else{2}
    if($LASTEXITCODE -ne $expected){throw "$($case.Name): expected $expected, got $LASTEXITCODE`n$output"}
    Write-Host "PASS $($case.Name)"
}
