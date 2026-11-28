# 需要已安装 Microsoft Edge；使用独立无头浏览器配置，不接触日常标签页。
param([string]$Exe="$PSScriptRoot/../build/gsim-cpp.exe")
$ErrorActionPreference='Stop'
$edge=Join-Path ${env:ProgramFiles(x86)} 'Microsoft/Edge/Application/msedge.exe'
if (!(Test-Path $edge)) { throw 'CDP 测试需要 Microsoft Edge' }
$temp=Join-Path ([IO.Path]::GetTempPath()) ('gsim-cdp-'+[guid]::NewGuid())
New-Item -ItemType Directory $temp | Out-Null
$browser=$null
$socket=$null
try {
    $html=Join-Path $temp 'keyboard-test.html'
    '<!doctype html><html><body><input id=t></body></html>' | Set-Content $html -Encoding utf8
    $pageUrl=([uri]$html).AbsoluteUri
    $browser=Start-Process -FilePath $edge -ArgumentList @('--headless=new','--no-first-run','--no-default-browser-check','--disable-background-networking','--remote-debugging-port=0',('--user-data-dir="'+$temp+'"'),$pageUrl) -WindowStyle Hidden -PassThru
    $portFile=Join-Path $temp 'DevToolsActivePort'
    $deadline=[DateTime]::UtcNow.AddSeconds(15)
    while (!(Test-Path $portFile) -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 100 }
    if (!(Test-Path $portFile)) { throw '浏览器未启动调试端口' }
    $port=[int](Get-Content $portFile)[0]
    $pages=Invoke-RestMethod "http://127.0.0.1:$port/json/list"
    $page=$pages | Where-Object type -eq 'page' | Select-Object -First 1
    $socket=[Net.WebSockets.ClientWebSocket]::new()
    $socket.ConnectAsync([uri]$page.webSocketDebuggerUrl,[Threading.CancellationToken]::None).GetAwaiter().GetResult() | Out-Null
    $script:cdpId=0
    function Invoke-Cdp([string]$Method, [hashtable]$Parameters) {
        $script:cdpId++
        $id=$script:cdpId
        $bytes=[Text.Encoding]::UTF8.GetBytes((@{id=$id;method=$Method;params=$Parameters}|ConvertTo-Json -Depth 12 -Compress))
        $timeout=[Threading.CancellationTokenSource]::new(10000)
        try {
            $socket.SendAsync([ArraySegment[byte]]::new($bytes),[Net.WebSockets.WebSocketMessageType]::Text,$true,$timeout.Token).GetAwaiter().GetResult() | Out-Null
            while ($true) {
                $buffer=[byte[]]::new(65536)
                $message=[IO.MemoryStream]::new()
                try {
                    do {
                        $read=$socket.ReceiveAsync([ArraySegment[byte]]::new($buffer),$timeout.Token).GetAwaiter().GetResult()
                        $message.Write($buffer,0,$read.Count)
                    } until ($read.EndOfMessage)
                    $reply=[Text.Encoding]::UTF8.GetString($message.ToArray())|ConvertFrom-Json
                } finally { $message.Dispose() }
                if ($reply.id -eq $id) {
                    if ($reply.error) { throw ($reply.error|ConvertTo-Json -Compress) }
                    return $reply.result
                }
            }
        } finally { $timeout.Dispose() }
    }
    function Evaluate([string]$Expression) {
        $result=Invoke-Cdp 'Runtime.evaluate' @{expression=$Expression;returnByValue=$true}
        if ($result.exceptionDetails) { throw ($result.exceptionDetails|ConvertTo-Json -Depth 8) }
        return $result.result.value
    }
    # 调试端口出现时初始 file 页面可能仍在导航；等加载完成再安装监听器。
    $ready=$false
    $deadline=[DateTime]::UtcNow.AddSeconds(10)
    while (!$ready -and [DateTime]::UtcNow -lt $deadline) {
        try { $ready=Evaluate "location.href.endsWith('keyboard-test.html') && document.readyState==='complete'" } catch { $ready=$false }
        if (!$ready) { Start-Sleep -Milliseconds 50 }
    }
    if (!$ready) { throw '浏览器测试页面未完成加载' }
    Evaluate "document.body.innerHTML='<input id=t>';document.querySelector('#t').focus();globalThis.keys=[];for(const type of ['keydown','keyup'])document.addEventListener(type,e=>keys.push({type:e.type,code:e.code,shift:e.shiftKey,ctrl:e.ctrlKey,alt:e.altKey}));true" | Out-Null
    $path=Join-Path $temp 'keys.json'
    @{version=1;options=@{backend='cdp';cdpPort=$port;cdpUrl='keyboard-test.html'};steps=@(
        @{action='keyDown';key='Ctrl'},@{action='keyPress';key='C';holdMs=40},@{action='keyUp';key='Ctrl'},
        @{action='keyDown';key='Shift'},@{action='keyPress';key='A';holdMs=40},@{action='keyUp';key='Shift'}
    )} | ConvertTo-Json -Depth 8 | Set-Content $path -Encoding utf8
    & $Exe run $path --no-render
    if ($LASTEXITCODE) { throw 'CDP 键盘执行失败' }
    $events=Evaluate 'keys'
    if ($events.Count -ne 8 -or $events[1].code -ne 'KeyC' -or !$events[1].ctrl -or $events[3].ctrl -or $events[5].code -ne 'KeyA' -or !$events[5].shift -or $events[7].shift) { throw ('CDP 组合键/修饰键错误：'+($events|ConvertTo-Json -Compress)) }
    if ((Evaluate 'document.querySelector("#t").value') -ne 'A') { throw 'CDP Shift+A 未输入大写 A' }
    Evaluate 'keys=[]' | Out-Null
    @{version=1;options=@{backend='cdp';cdpPort=$port};steps=@(@{action='keyDown';key='Alt'},@{action='wait';ms=2000},@{action='keyUp';key='Alt'})} | ConvertTo-Json -Depth 8 | Set-Content $path -Encoding utf8
    & $Exe run $path --no-render --cancel-after 150
    if ($LASTEXITCODE -ne 130) { throw 'CDP 取消退出码错误' }
    $events=Evaluate 'keys'
    if ($events.Count -ne 2 -or $events[0].type -ne 'keydown' -or $events[1].type -ne 'keyup' -or $events[1].alt) { throw 'CDP 取消未正确释放 Alt' }
    # 两个独立连接落到同一真实页面：浏览器输入状态必须互斥。
    Evaluate 'keys=[]' | Out-Null
    @{version=1;options=@{backend='cdp';cdpPort=$port};mice=@(
        @{id='first';steps=@(@{action='keyDown';key='Ctrl'},@{action='wait';ms=200},@{action='keyUp';key='Ctrl'})},
        @{id='second';steps=@(@{action='keyPress';key='B';holdMs=80})}
    )} | ConvertTo-Json -Depth 10 | Set-Content $path -Encoding utf8
    & $Exe run $path --no-render
    if ($LASTEXITCODE) { throw 'CDP 多鼠标执行失败' }
    $events=Evaluate 'keys'
    if ($events.Count -ne 4 -or $events[0].code -ne 'ControlLeft' -or $events[1].type -ne 'keyup' -or $events[2].code -ne 'KeyB' -or $events[2].ctrl) { throw ('CDP 多轨按键交叉：'+($events|ConvertTo-Json -Compress)) }
    Evaluate "globalThis.clicks=[];document.body.innerHTML='<button id=go>go</button>';for(const type of ['mousedown','mouseup'])document.addEventListener(type,e=>clicks.push({type,button:e.button,buttons:e.buttons}));true" | Out-Null
    @{version=1;options=@{backend='cdp';cdpPort=$port};mice=@(
        @{id='first';steps=@(@{action='click';target=@{by='selector';value='#go'}})},
        @{id='second';steps=@(@{action='click';button='right';target=@{by='selector';value='#go'}})}
    )} | ConvertTo-Json -Depth 10 | Set-Content $path -Encoding utf8
    & $Exe run $path --no-render
    if ($LASTEXITCODE) { throw 'CDP 多轨元素点击失败' }
    $clicks=Evaluate 'clicks'
    if ($clicks.Count -ne 4 -or $clicks[0].button -ne 0 -or $clicks[1].type -ne 'mouseup' -or $clicks[2].button -ne 2 -or $clicks[2].buttons -ne 2 -or $clicks[3].buttons -ne 0) { throw ('CDP 点击按钮状态错误：'+($clicks|ConvertTo-Json -Compress)) }
    # 第二个蜂群任务必须从目标解析完成后计时；准备耗时不能压缩按住时长。
    Evaluate "document.body.innerHTML='';globalThis.timedKeys=[];for(const type of ['keydown','keyup'])document.addEventListener(type,e=>timedKeys.push({type,at:performance.now()}));setTimeout(()=>{document.body.innerHTML='<button id=late>late</button>'},1400);true" | Out-Null
    @{version=1;options=@{backend='cdp';cdpPort=$port;swarm=@{enabled=$true;concurrency=1;travelMs=80;seed=42}};tasks=@(
        @{id='first';at=@(100,100);steps=@(@{action='wait';ms=80})},
        @{id='late';at=@(100,100);steps=@(@{action='keyPress';key='D';holdMs=220},@{action='click';target=@{by='selector';value='#late'}})}
    )} | ConvertTo-Json -Depth 12 | Set-Content $path -Encoding utf8
    & $Exe run $path --no-render
    if ($LASTEXITCODE) { throw 'CDP 蜂群延迟目标执行失败' }
    $timed=Evaluate 'timedKeys'
    if ($timed.Count -ne 2 -or $timed[1].at-$timed[0].at -lt 180) { throw '蜂群准备耗时压缩了新任务按键时长' }
    Write-Host '通过：蜂群延迟目标不压缩新任务按住时长'
    Write-Host '通过：CDP 同页面多轨键盘互斥、元素点击及右键状态'
    Write-Host '通过：CDP 真实浏览器组合键、Shift 文本及取消释放'
} finally {
    if ($socket) { $socket.Dispose() }
    if ($browser -and !$browser.HasExited) { Stop-Process -Id $browser.Id -Force -ErrorAction SilentlyContinue; $browser.WaitForExit(3000) | Out-Null }
    # 只清理本测试创建的唯一配置目录；等待浏览器子进程释放文件。
    for ($attempt=0;$attempt -lt 10;$attempt++) {
        try { Remove-Item -LiteralPath $temp -Recurse -Force; break } catch { if ($attempt -eq 9) { Write-Warning "测试目录暂未释放：$temp" }; Start-Sleep -Milliseconds 200 }
    }
}
