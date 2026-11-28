$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
$exe=Join-Path $root 'build/gsim-cpp.exe'
$cases=@(
    @{Name='animated legacy'; Valid=$true; Json='{"version":1,"options":{"animations":{"enabled":true,"fadeMs":180,"teleportMs":240}},"steps":[{"action":"move","x":100,"y":100,"duration":0}]}'},
    @{Name='swarm task'; Valid=$true; Json='{"version":1,"options":{"swarm":{"enabled":true,"concurrency":2,"seed":42}},"tasks":[{"id":"a","at":[100,200],"steps":[{"action":"wait","ms":10}]}]}'},
    @{Name='swarm disabled'; Valid=$false; Json='{"version":1,"tasks":[{"id":"a","at":[100,200],"steps":[{"action":"wait","ms":10}]}]}'},
    @{Name='missing task point'; Valid=$false; Json='{"version":1,"options":{"swarm":{"enabled":true}},"tasks":[{"id":"a","steps":[{"action":"wait","ms":10}]}]}'},
    @{Name='unreleased drag'; Valid=$false; Json='{"version":1,"options":{"swarm":{"enabled":true}},"tasks":[{"id":"a","at":[100,200],"steps":[{"action":"down"}]}]}'},
    @{Name='empty concurrency'; Valid=$false; Json='{"version":1,"options":{"swarm":{"enabled":true,"concurrency":0}},"tasks":[{"id":"a","at":[100,200],"steps":[{"action":"wait","ms":10}]}]}'},
    @{Name='auto mode conflict'; Valid=$false; Json='{"version":1,"options":{"swarm":{"enabled":true},"autoMouse":{"enabled":true,"spawn":[0,0]}},"tasks":[{"id":"a","at":[100,200],"steps":[{"action":"wait","ms":10}]}]}'},
    @{Name='invalid animation duration'; Valid=$false; Json='{"version":1,"options":{"animations":{"enabled":true,"fadeMs":-1}},"steps":[{"action":"wait","ms":10}]}'},
    @{Name='swarm needs tasks'; Valid=$false; Json='{"version":1,"options":{"swarm":{"enabled":true}},"steps":[{"action":"wait","ms":10}]}'},
    @{Name='duplicate task id'; Valid=$false; Json='{"version":1,"options":{"swarm":{"enabled":true}},"tasks":[{"id":"a","at":[1,1],"steps":[{"action":"wait","ms":1}]},{"id":"a","at":[2,2],"steps":[{"action":"wait","ms":1}]}]}' }
)
$path=Join-Path $root 'build/swarm-validation.json'
foreach($case in $cases){
    [IO.File]::WriteAllText($path,$case.Json,[Text.UTF8Encoding]::new($false))
    $output=& $exe validate $path 2>&1
    $expected=if($case.Valid){0}else{2}
    if($LASTEXITCODE -ne $expected){throw "$($case.Name): expected $expected, got $LASTEXITCODE`n$output"}
    Write-Host "PASS $($case.Name)"
}
