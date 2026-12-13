#include "backends.h"
#include "multi_mouse.h"
#include "timeline.h"
#include "render.h"
#include <stdexcept>
#include <cstdio>
#include <vector>
#include <fstream>
#include <string>
#include <future>
#include <mutex>
#include <thread>

struct MouseEvent { HWND hwnd; UINT message; WPARAM buttons; LPARAM point; ULONGLONG at; };
std::vector<MouseEvent> events;
std::mutex eventMutex;
void clearEvents() { std::lock_guard lock(eventMutex); events.clear(); }
std::vector<MouseEvent> copyEvents() { std::lock_guard lock(eventMutex); return events; }
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void testAutoMouseTravel() {
    Script script;
    script.options.autoMouse.enabled=true;
    script.options.autoMouse.spawn=PointI{0,0};
    script.options.easing.preset=EasingPreset::Linear;
    Step move; move.x=100; move.y=0; move.duration=100;
    script.steps.push_back(move);
    Timeline timeline; std::string error;
    require(timeline.build(script,1000,0,{},error),"build automatic timeline");
    require(timeline.frameAt(50).x==50,"automatic travel must start at spawn, not initial cursor");
}
void testCursorAnimations() {
    Script script; script.options.animations.enabled=true;
    script.options.animations.fadeMs=0; script.options.animations.teleportMs=200;
    Step move; move.x=200; move.y=100; move.duration=0;
    script.steps.push_back(move);
    Step wait; wait.kind=Step::Kind::Wait; wait.ms=500; script.steps.push_back(wait);
    Timeline timeline; std::string error;
    require(timeline.build(script,0,0,{},error),"build teleport animation");
    require(timeline.frameAt(100).opacity==0.5 && timeline.frameAt(100).scale<1,"zero move must grow and fade target without delaying input");
    require(timeline.actions()[0].atMs==0 && timeline.actions()[0].x==200,"animation must not delay logical move");
    const auto poses=timeline.visualPosesAt(100);
    require(poses.size()==2 && poses[0].frame.x==200 && poses[1].frame.x==0,"teleport must display both endpoints");
    require(poses[1].frame.opacity==0.5 && poses[1].frame.scale<1 && !poses[1].ripples,"source ghost shrinks and has no ripple");
    script.options.animations.fadeMs=100;
    script.steps.erase(script.steps.begin());
    require(timeline.build(script,0,0,{},error),"build lifecycle fade");
    require(timeline.cursorFrameAt(0,50).opacity==0.5 && timeline.cursorFrameAt(0,550).opacity==0.5,"fade in and fade out use independent visual time");
    script.steps.clear();
    Step down; down.kind=Step::Kind::Down; script.steps.push_back(down); script.steps.push_back(move);
    Step up; up.kind=Step::Kind::Up; script.steps.push_back(up);
    require(timeline.build(script,0,0,{},error),"build held teleport");
    require(timeline.cursors()[0].teleports.empty(),"held mouse disables double endpoint animation");
    script.steps.clear(); script.options.autoMouse.enabled=true;
    script.options.autoMouse.spawn=PointI{0,0}; script.options.autoMouse.maxCount=2;
    for(int x : {100,40,10,1}) { move.x=x;move.y=0;script.steps.push_back(move); }
    require(timeline.build(script,1000,0,{},error),"build instantaneous replacement animations");
    require(timeline.cursors().size()==5 && timeline.visualPosesAt(50).size()<=6,"rapid replacement keeps animation window capacity bounded");

}
void testAnimationPixels() {
    SvgPath svg; std::string error;
    require(parseSvgPath("M0 0 L0 24 L6 18 L12 24 L16 21 L10 15 L20 15 Z",svg,error),"parse test cursor");
    Options options; options.scale=4; options.trail=false;
    Renderer renderer; Canvas canvas;
    require(renderer.initialize(svg,options,error) && canvas.create(renderer.canvasSize(),renderer.canvasSize(),error),"initialize animation renderer");
    renderer.attachCanvas(canvas.dc(),canvas.bits());
    const ScreenMetrics screen{0,0,1920,1080}; SceneBounds bounds;
    auto alpha=[&](double opacity,double scale,const char* file) {
        Frame frame; frame.x=500; frame.y=400; frame.opacity=opacity; frame.scale=scale; frame.trail=false;
        require(renderer.render(canvas.dc(),frame,100,{},screen,bounds,error),"render animation pixels");
        unsigned long long sum=0;
        const auto* pixels=static_cast<const unsigned char*>(canvas.bits());
        for(int i=0;i<renderer.canvasSize()*renderer.canvasSize();++i) sum+=pixels[i*4+3];
        require(renderer.saveSnapshot(file,bounds,error),"save animation inspection frame");
        return sum;
    };
    const auto full=alpha(1,1,"build/animation-full.bmp");
    const auto fade=alpha(0.5,1,"build/animation-fade.bmp");
    const auto reduced=alpha(0.5,0.5,"build/animation-small.bmp");
    require(full>0 && fade>full*0.4 && fade<full*0.7,"fade must reduce rendered alpha despite overlapping shadow and fill");
    require(reduced<fade*0.4 && reduced>fade*0.15,"shrink must reduce rendered cursor area");
    require(alpha(0,1,"build/animation-hidden.bmp")==0,"fully faded canvas is transparent");
}
void testSwarmFlightTimeline() {
    Script task; task.start=PointI{100,200};
    Step drag; drag.kind=Step::Kind::Drag; drag.to=PointI{300,200}; drag.dragDuration=100; task.steps.push_back(drag);
    Timeline timeline; std::string error;
    require(timeline.buildSwarm(task,PointI{-64,500},PointI{1000,-64},200,{},error),"build swarm drag timeline");
    require(timeline.durationMs()==500 && timeline.actions().front().atMs==200 && timeline.actions().back().atMs==300,"swarm flights must not send input and must surround whole drag");
    require(timeline.cursorFrameAt(0,0).x==-64 && timeline.cursorFrameAt(0,500).x==1000,"swarm flight endpoints");
    const ScreenMetrics screen{-500,-200,1600,1000};
    bool edges[4]{};
    for (std::size_t i=0;i<80;++i) {
        const auto a=swarmFlight(screen,42,i), b=swarmFlight(screen,42,i);
        require(a.entry.x==b.entry.x && a.entry.y==b.entry.y && a.exit.x==b.exit.x && a.exit.y==b.exit.y,"seed reproduces flights");
        for (auto point : {a.entry,a.exit}) {
            const bool left=point.x==screen.x-64, right=point.x==screen.x+screen.width+64;
            const bool top=point.y==screen.y-64, bottom=point.y==screen.y+screen.height+64;
            require(left || right || top || bottom,"random flight must use an outer screen edge");
            if(left) edges[0]=true; if(right) edges[1]=true; if(top) edges[2]=true; if(bottom) edges[3]=true;
        }
    }
    require(edges[0] && edges[1] && edges[2] && edges[3],"demo seed must exercise all four edges");
}
void testAutoMouseGroups() {
    Script script;
    script.options.autoMouse.enabled=true;
    script.options.autoMouse.spawn=PointI{0,0};
    script.options.autoMouse.maxCount=3;
    script.options.easing.preset=EasingPreset::Linear;
    auto move=[&](int x) { Step step; step.x=x; step.duration=100; script.steps.push_back(step); };
    move(100); move(1100); move(-100); move(1);
    Timeline timeline; std::string error;
    require(timeline.build(script,1000,0,{},error),"build replacement timeline");
    const auto& spans=timeline.stepSpans();
    require(spans[0].cursorId==1 && spans[1].cursorId==0 && spans[2].cursorId==2 && spans[3].cursorId==3,"reuse nearest cursor and replace oldest at capacity");
    const auto& paths=timeline.cursors();
    require(paths.size()==4 && paths[1].retiredMs==300 && !paths[1].visibleAt(300),"oldest derived cursor retired at new birth");
    require(paths[0].visibleAt(10000) && paths[2].visibleAt(10000),"initial and newer derived cursors preserved");
    require(paths[1].slot==paths[3].slot,"retirement reuses bounded visual resource");
    require(timeline.cursorFrameAt(0,350).x==1100 && timeline.cursorFrameAt(2,350).x==-100,"inactive cursors remain parked");
    require(timeline.cursorFrameAt(3,350).x==0.5,"replacement starts at spawn rather than evicted location");
    script.options.animations.enabled=true;
    script.options.animations.fadeMs=100;
    require(timeline.build(script,1000,0,{},error),"build animated replacement");
    const auto retired=timeline.visualPosesAt(350);
    auto ghost=std::find_if(retired.begin(),retired.end(),[](const CursorPose& pose){return pose.cursor==1;});
    require(ghost!=retired.end() && !ghost->ripples && ghost->frame.opacity==0.5,"retired cursor fades without input or ripples");
    script.options.animations.enabled=false;
    script.options.autoMouse.replaceOldest=false;
    require(timeline.build(script,1000,0,{},error),"build stop adding timeline");
    require(timeline.cursors().size()==3 && timeline.stepSpans()[3].cursorId==1,"full stopAdding group uses nearest existing member");
    script.options.autoMouse.maxCount=1;
    script.options.autoMouse.replaceOldest=true;
    require(timeline.build(script,1000,0,{},error),"build count one timeline");
    require(timeline.cursors().size()==1,"count one must never evict initial cursor");
    script.steps.clear(); script.options.autoMouse.maxCount=3;
    move(40); move(70);
    require(timeline.build(script,100,0,{},error),"build tie timeline");
    require(timeline.cursors().size()==2 && timeline.stepSpans()[1].cursorId==1,"equal distances prefer active member");
    script.steps.clear(); move(0);
    require(timeline.build(script,0,0,{},error),"build spawn tie timeline");
    require(timeline.cursors().size()==1,"equal spawn distance must not create cursor");
    script.steps.clear();
    Step down; down.kind=Step::Kind::KeyDown; parseKey("Ctrl",down.key); script.steps.push_back(down);
    move(100);
    Step up=down; up.kind=Step::Kind::KeyUp; script.steps.push_back(up); move(0);
    require(timeline.build(script,1000,0,{},error),"build pinned key timeline");
    require(timeline.stepSpans()[1].cursorId==0 && timeline.stepSpans()[3].cursorId==1,"held keyboard pins executor until release");
    script.steps[0].kind=Step::Kind::Down; script.steps[2].kind=Step::Kind::Up;
    require(timeline.build(script,1000,0,{},error),"build pinned mouse timeline");
    require(timeline.stepSpans()[1].cursorId==0 && timeline.stepSpans()[3].cursorId==1,"held mouse pins executor until release");
    script.steps.clear(); move(1); move(1000);
    script.steps[0].duration=0; script.steps[1].duration=0;
    script.options.autoMouse.maxCount=2;
    require(timeline.build(script,1000,0,{},error),"build zero duration selection");
    require(timeline.stepSpans()[0].cursorId==1 && timeline.stepSpans()[1].cursorId==0,"zero duration steps preserve selection order");
    script.steps[0].duration=100;
    script.steps[1].x=1100;
    require(timeline.build(script,1000,0,{},error),"build future zero duration reuse");
    require(timeline.cursorFrameAt(0,50).x==1000,"parked initial cursor must not jump to a future zero duration destination");
}
void testAutoMouseInheritance() {
    const std::string json=R"({"version":1,"options":{"autoMouse":{"enabled":true,"spawn":[10,20],"maxCount":2}},"mice":[{"id":"a","options":{"autoMouse":{"overflow":"stopAdding"}},"steps":[{"action":"move","x":10,"y":20,"duration":0}]},{"id":"b","options":{"autoMouse":{"enabled":false}},"steps":[{"action":"move","x":10,"y":20,"duration":0}]}]})";
    gjson::Value value; std::string error; Script script;
    require(gjson::Parser(json).parse(value,error) && parseScript(value,script,error),"parse deep inherited automatic config");
    require(checkSemantics(script).empty(),"inherited automatic config semantics");
    const auto& automatic=script.mice[0].options.autoMouse;
    require(automatic.enabled && automatic.spawn->x==10 && automatic.spawn->y==20 && automatic.maxCount==2 && !automatic.replaceOldest,"child overflow must preserve inherited enable, spawn and capacity");
    Timeline a,b;
    require(a.build(script.mice[0],1000,1000,{},error) && b.build(script.mice[1],1000,1000,{},error),"build independently enabled groups");
    require(a.cursors().size()==2 && b.cursors().size()==1,"one group can disable inherited auto feature without affecting another");
}
LRESULT CALLBACK receiver(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP ||
        msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP || msg==WM_KEYDOWN || msg==WM_KEYUP) {
        std::lock_guard lock(eventMutex);
        events.push_back({hwnd, msg, wp, lp,GetTickCount64()}); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
void testPinnedDrag(HWND a, HWND b) {
    RECT ar{}, br{}; GetWindowRect(a, &ar); GetWindowRect(b, &br);
    const int ax=ar.left+30, ay=ar.top+50, bx=br.left+30, by=br.top+50;
    WmBackend backend; std::string error;
    clearEvents();
    require(backend.buttonDown(ax,ay,MouseButton::Left,false,error), "down");
    require(backend.move(bx,by,MK_LBUTTON,error), "drag move");
    require(backend.buttonUp(bx,by,MouseButton::Left,error), "up");
    pumpMessages();
    auto received=copyEvents();
    require(received.size()>=3, "three drag messages");
    for (const auto& event : received) require(event.hwnd==a, "drag must remain in original window");
    POINT expected{bx,by}; ScreenToClient(a,&expected);
    require(static_cast<short>(LOWORD(received[2].point))==expected.x, "release coordinates relative to original receiver");
    clearEvents();
    require(backend.move(bx,by,0,error), "move after release"); pumpMessages();
    received=copyEvents();
    require(!received.empty() && received[0].hwnd==b, "hover resumes hit testing");
}
int runScript(const std::string& exe, const std::string& json, const char* flags="", bool render=false, int visibleLimit=0, bool layered=false) {
    std::ofstream("build/multi-runtime.json",std::ios::binary) << json;
    std::wstring command=utf8ToWide("\""+exe+"\" run build/multi-runtime.json "+(render?"":"--no-render ")+flags);
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES),nullptr,TRUE};
    HANDLE log=CreateFileW(L"build/multi-child.log",GENERIC_WRITE,FILE_SHARE_READ,&attributes,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    STARTUPINFOW si{}; si.cb=sizeof(si); si.dwFlags=STARTF_USESTDHANDLES; si.hStdOutput=log; si.hStdError=log;
    PROCESS_INFORMATION pi{};
    // layered=true 强制走 CPU 分层窗口回退路径，覆盖两种呈现方式。
    if (layered) SetEnvironmentVariableW(L"GSIM_NO_DCOMP", L"1");
    else SetEnvironmentVariableW(L"GSIM_NO_DCOMP", nullptr);
    require(CreateProcessW(nullptr,command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi)!=0,"start CLI");
    const ULONGLONG deadline=GetTickCount64()+10000;
    struct OverlayCheck { DWORD process; int count=0; bool valid=true; bool layered=false; };
    int maximum=0;
    while (WaitForSingleObject(pi.hProcess,5)==WAIT_TIMEOUT && GetTickCount64()<deadline) {
        pumpMessages();
        if (render) {
            OverlayCheck check{pi.dwProcessId};
            check.layered=layered;
            EnumWindows([](HWND window, LPARAM parameter)->BOOL {
                auto& check=*reinterpret_cast<OverlayCheck*>(parameter);
                DWORD process=0; GetWindowThreadProcessId(window,&process);
                if (process!=check.process || !IsWindowVisible(window)) return TRUE;
                wchar_t title[128]{}; GetWindowTextW(window,title,128);
                if (std::wstring(title).find(L"自动化提示") != std::wstring::npos) return TRUE;
                ++check.count;
                const auto style=GetWindowLongPtrW(window,GWL_EXSTYLE);
                const DWORD expected=WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOPMOST;
                if (check.layered) check.valid=check.valid && (style&WS_EX_LAYERED)!=0;
                check.valid=check.valid && (style&expected)==expected && !(GetWindowLongPtrW(window,GWL_STYLE)&WS_CAPTION);
                return TRUE;
            },reinterpret_cast<LPARAM>(&check));
            require(check.valid,"every cursor overlay must be transparent, topmost and non-activating");
            if (visibleLimit) require(check.count<=visibleLimit,"automatic mouse overlays must obey group capacity");
            maximum=std::max(maximum,check.count);
        }
    }
    DWORD code=999;
    if (WaitForSingleObject(pi.hProcess,0)!=WAIT_OBJECT_0) { TerminateProcess(pi.hProcess,99); }
    GetExitCodeProcess(pi.hProcess,&code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(log); pumpMessages();
    // PostMessage 的接收线程可能晚于发送进程退出才获得调度。
    const ULONGLONG drainUntil=GetTickCount64()+40;
    while (GetTickCount64()<drainUntil) { pumpMessages(); Sleep(2); }
    if (render) require(maximum>=(layered?2:1),layered?"two visible cursor overlays must coexist"
                                                       :"merged composition overlay must be visible");
    return static_cast<int>(code);
}
void testAutoMouseCli(const std::string& exe, HWND a, HWND b) {
    RECT ar{},br{}; GetWindowRect(a,&ar); GetWindowRect(b,&br);
    const int ax=ar.left+30,ay=ar.top+50,bx=br.left+30,by=br.top+50;
    auto move=[](int x,int y) { return "{\"action\":\"move\",\"x\":"+std::to_string(x)+",\"y\":"+std::to_string(y)+",\"duration\":100}"; };
    const std::string prefix="{\"version\":1,\"options\":{\"autoMouse\":{\"enabled\":true,\"spawn\":["+std::to_string(bx)+","+std::to_string(by)+"],\"maxCount\":2}},\"mice\":[{\"id\":\"group\",\"start\":["+std::to_string(ax)+","+std::to_string(ay)+"],\"steps\":[";
    const std::string json=prefix+move(bx,by)+",{\"action\":\"click\"},"+move(ax,ay)+",{\"action\":\"click\"},{\"action\":\"wait\",\"ms\":150}]}]}";
    clearEvents(); require(runScript(exe,json,"",true,2)==0,"automatic group rendered CLI");
    std::vector<HWND> clicks;
    for (const auto& event : copyEvents()) if(event.message==WM_LBUTTONDOWN) clicks.push_back(event.hwnd);
    require(clicks==std::vector<HWND>{b,a},"clicks follow derived then reused initial cursor");
    const std::string cancel=prefix+move(bx,by)+",{\"action\":\"down\"},{\"action\":\"wait\",\"ms\":1000},{\"action\":\"up\"}]}]}";
    clearEvents(); require(runScript(exe,cancel,"--cancel-after 250")==130,"automatic derived cursor cancellation");
    std::vector<UINT> buttons;
    for (const auto& event : copyEvents()) if(event.message==WM_LBUTTONDOWN || event.message==WM_LBUTTONUP) {
        require(event.hwnd==b,"derived input cleanup remains at its receiver"); buttons.push_back(event.message);
    }
    require(buttons==std::vector<UINT>{WM_LBUTTONDOWN,WM_LBUTTONUP},"cancel releases derived held mouse");
}
void testCli(const std::string& exe, HWND a, bool render=false) {
    RECT rect{}; GetWindowRect(a,&rect);
    const std::string point="["+std::to_string(rect.left+30)+","+std::to_string(rect.top+50)+"]";
    const std::string json="{\"version\":1,\"mice\":[{\"id\":\"a\",\"start\":"+point+",\"steps\":[{\"action\":\"click\",\"holdMs\":200}]},{\"id\":\"b\",\"start\":"+point+",\"steps\":[{\"action\":\"click\",\"button\":\"right\",\"holdMs\":200}]}]}";
    clearEvents(); require(runScript(exe,json,"",render)==0,"multi CLI success");
    std::vector<UINT> buttons;
    for (const auto& event : copyEvents()) if (event.message!=WM_MOUSEMOVE) buttons.push_back(event.message);
    if (buttons!=std::vector<UINT>{WM_LBUTTONDOWN,WM_LBUTTONUP,WM_RBUTTONDOWN,WM_RBUTTONUP})
        for (const auto& event : copyEvents()) std::printf("unexpected receiver=%p message=%x\n",event.hwnd,event.message);
    require(buttons==std::vector<UINT>{WM_LBUTTONDOWN,WM_LBUTTONUP,WM_RBUTTONDOWN,WM_RBUTTONUP},"same target clicks must serialize");
    ULONGLONG down=0, up=0;
    for (const auto& event : copyEvents()) {
        if (event.message==WM_RBUTTONDOWN) down=event.at;
        if (event.message==WM_RBUTTONUP) up=event.at;
    }
    require(up>=down+160,"waiting must preserve the second click hold duration");
    if (render) {
        // 同场景再跑一遍 CPU 分层窗口回退路径，确认合并合成与逐窗合成两种呈现都可用。
        clearEvents();
        require(runScript(exe,json,"",true,0,true)==0,"layered fallback render");
    }
}

std::string point(HWND hwnd) {
    RECT rect{}; GetWindowRect(hwnd,&rect);
    return "["+std::to_string(rect.left+30)+","+std::to_string(rect.top+50)+"]";
}
std::vector<UINT> messages() {
    std::vector<UINT> result;
    for (const auto& event : copyEvents()) if (event.message!=WM_MOUSEMOVE) result.push_back(event.message);
    return result;
}
std::string clicks(HWND a, HWND b, int holdA, int holdB, const std::string& options="{}") {
    return "{\"version\":1,\"options\":"+options+",\"mice\":[{\"id\":\"a\",\"start\":"+point(a)+",\"steps\":[{\"action\":\"click\",\"holdMs\":"+std::to_string(holdA)+"}]},{\"id\":\"b\",\"start\":"+point(b)+",\"steps\":[{\"action\":\"click\",\"button\":\"right\",\"holdMs\":"+std::to_string(holdB)+"}]}]}";
}
void testArbiter() {
    InputArbiter arbiter;
    require(arbiter.acquire(0,"page-a"),"first owner");
    require(!arbiter.acquire(1,"page-a") && !arbiter.acquire(2,"page-a"),"queued contenders");
    require(arbiter.acquire(3,"page-b"),"independent resource");
    require(arbiter.acquire(0,"page-a"),"owner can complete gesture despite queue");
    arbiter.release(0);
    require(!arbiter.acquire(2,"page-a") && arbiter.acquire(1,"page-a"),"FIFO waiter priority");
    arbiter.release(1); require(arbiter.acquire(2,"page-a"),"second waiter");
    arbiter.release(2); arbiter.release(3);
    require(arbiter.acquire(4,"page-a"),"reusable resource");
    require(!arbiter.acquire(5,"page-a"),"wait on old resource");
    require(arbiter.acquire(6,"page-b") && !arbiter.acquire(5,"page-b"),"retarget pending request");
    arbiter.release(4);
    require(arbiter.acquire(7,"page-a"),"retarget removes stale waiter");
}
void testRuntime(const std::string& exe, HWND a, HWND separateThread) {
    clearEvents();
    require(runScript(exe,clicks(a,separateThread,500,100))==0,"parallel clicks");
    const auto parallel=messages();
    const auto ld=std::find(parallel.begin(),parallel.end(),UINT(WM_LBUTTONDOWN)), rd=std::find(parallel.begin(),parallel.end(),UINT(WM_RBUTTONDOWN));
    const auto lu=std::find(parallel.begin(),parallel.end(),UINT(WM_LBUTTONUP)), ru=std::find(parallel.begin(),parallel.end(),UINT(WM_RBUTTONUP));
    require(parallel.size()==4 && ld<ru && rd<ru && ru<lu,"different GUI threads must overlap");
    puts("PASS independent windows overlap");
    clearEvents();
    require(runScript(exe,clicks(a,separateThread,2000,2000),"--cancel-after 150")==130,"cancel exit");
    const auto cancelled=messages();
    if (cancelled.size()!=4) for (const auto& event : copyEvents()) std::printf("cancel receiver=%p message=%x\n",event.hwnd,event.message);
    require(cancelled.size()==4 && std::count(cancelled.begin(),cancelled.end(),UINT(WM_LBUTTONUP))==1 &&
        std::count(cancelled.begin(),cancelled.end(),UINT(WM_RBUTTONUP))==1,"cancel releases every mouse");
    puts("PASS cancel releases both mice");
    clearEvents();
    require(runScript(exe,clicks(a,a,500,100,"{\"conflictTimeoutMs\":100}"))==3,"conflict timeout exit");
    require(messages()==std::vector<UINT>{WM_LBUTTONDOWN,WM_LBUTTONUP},"timeout releases owner without dispatching waiter");
    puts("PASS conflict timeout cleanup");
    const std::string chord="{\"version\":1,\"options\":{\"keyboardWindow\":\"GSimmouse multi A\"},\"mice\":[{\"id\":\"key\",\"start\":"+point(a)+",\"steps\":[{\"action\":\"keyDown\",\"key\":\"Ctrl\"},{\"action\":\"wait\",\"ms\":200},{\"action\":\"keyUp\",\"key\":\"Ctrl\"}]},{\"id\":\"mouse\",\"start\":"+point(a)+",\"steps\":[{\"action\":\"click\",\"button\":\"right\",\"holdMs\":50}]}]}";
    clearEvents(); require(runScript(exe,chord)==0,"keyboard and mouse arbitration");
    require(messages()==std::vector<UINT>{WM_KEYDOWN,WM_KEYUP,WM_RBUTTONDOWN,WM_RBUTTONUP},"mouse must wait for keyboard chord");
    puts("PASS keyboard and mouse exclusion");
    RECT rect{}; GetWindowRect(separateThread,&rect);
    const std::string cross="{\"version\":1,\"mice\":[{\"id\":\"key\",\"start\":"+point(a)+",\"steps\":[{\"action\":\"keyDown\",\"key\":\"Ctrl\"},{\"action\":\"move\",\"x\":"+std::to_string(rect.left+30)+",\"y\":"+std::to_string(rect.top+50)+",\"duration\":20},{\"action\":\"keyUp\",\"key\":\"Ctrl\"}]}]}";
    clearEvents(); require(runScript(exe,cross)==3,"cross resource held transaction rejected");
    require(messages()==std::vector<UINT>{WM_KEYDOWN,WM_KEYUP},"cross resource failure releases held key");
    puts("PASS cross resource deadlock prevention");
    const std::string visual="{\"version\":1,\"mice\":[{\"id\":\"a\",\"start\":[200,450],\"steps\":[{\"action\":\"wait\",\"ms\":500}]},{\"id\":\"b\",\"start\":[500,450],\"steps\":[{\"action\":\"wait\",\"ms\":500}]}]}";
    require(runScript(exe,visual,"",true)==0,"render multiple cursors");
    puts("PASS simultaneous cursor overlays");
}
void testSwarmRuntime(const std::string& exe, HWND a, HWND b, HWND separateThread) {
    auto tasks=[&](int count, HWND second, int hold, int concurrency=2) {
        std::string json="{\"version\":1,\"options\":{\"swarm\":{\"enabled\":true,\"concurrency\":"+std::to_string(concurrency)+",\"travelMs\":80,\"seed\":42}},\"tasks\":[";
        for (int i=0;i<count;++i) {
            if(i) json+=",";
            json+="{\"id\":\"task"+std::to_string(i)+"\",\"at\":"+point(i%2?second:a)+",\"steps\":[{\"action\":\"down\"},{\"action\":\"wait\",\"ms\":"+std::to_string(hold)+"},{\"action\":\"up\"}]}";
        }
        return json+"]}";
    };
    clearEvents(); require(runScript(exe,tasks(8,b,80),"",true,2)==0,"swarm recycles two workers across eight tasks");
    const auto sequential=messages();
    require(sequential.size()==16,"every swarm task executes once");
    for(std::size_t i=0;i<sequential.size();i+=2)
        require(sequential[i]==WM_LBUTTONDOWN && sequential[i+1]==WM_LBUTTONUP,"same GUI resource serializes entire task gesture");
    // Tasks containing only waits must generate no native move messages during their flights.
    clearEvents();
    const std::string idle="{\"version\":1,\"options\":{\"swarm\":{\"enabled\":true,\"travelMs\":80}},\"tasks\":[{\"id\":\"idle\",\"at\":"+point(a)+",\"steps\":[{\"action\":\"wait\",\"ms\":80}]}]}";
    require(runScript(exe,idle)==0 && copyEvents().empty(),"swarm flight sends no native input");
    clearEvents(); require(runScript(exe,tasks(2,separateThread,200))==0,"swarm separate resources run concurrently");
    const auto parallel=messages();
    require(parallel==std::vector<UINT>{WM_LBUTTONDOWN,WM_LBUTTONDOWN,WM_LBUTTONUP,WM_LBUTTONUP},"independent swarm gestures overlap");
    clearEvents(); require(runScript(exe,tasks(5,b,1000,1),"--cancel-after 250")==130,"swarm cancel mid hold");
    require(messages()==std::vector<UINT>{WM_LBUTTONDOWN,WM_LBUTTONUP},"cancel releases active gesture and never dispatches pending tasks");
    for(const auto& event:copyEvents()) require(event.hwnd==a,"swarm cleanup targets original receiver");
    RECT br{}; GetWindowRect(b,&br);
    const std::string drag="{\"version\":1,\"options\":{\"animations\":{\"enabled\":true},\"swarm\":{\"enabled\":true,\"travelMs\":80}},\"tasks\":[{\"id\":\"drag\",\"at\":"+point(a)+",\"steps\":[{\"action\":\"drag\",\"to\":["+std::to_string(br.left+30)+","+std::to_string(br.top+50)+"],\"duration\":200}]}]}";
    clearEvents(); require(runScript(exe,drag)==0,"swarm drag crosses receiver bounds");
    require(messages()==std::vector<UINT>{WM_LBUTTONDOWN,WM_LBUTTONUP},"swarm drag is one complete gesture");
    for(const auto& event:copyEvents()) require(event.hwnd==a,"swarm drag remains on original receiver");
    puts("PASS swarm worker reuse, concurrency, flights, drag and cancellation");
}
void testUiaIdentity(HWND covering, HWND targetWindow) {
    UiaBackend uia; WmBackend wm; std::string error, expected, actual, occluder;
    TargetSelector target; target.by=TargetBy::Name; target.value="GSimmouse multi button"; target.window="GSimmouse multi thread";
    PointI center;
    require(uia.resolveTarget(target,center,error),"resolve UIA button");
    require(wm.inputResource(center.x,center.y,false,std::nullopt,expected,error),"uncovered input resource");
    RECT before{}, rect{}; GetWindowRect(covering,&before); GetWindowRect(targetWindow,&rect);
    SetWindowPos(covering,HWND_TOPMOST,rect.left,rect.top,rect.right-rect.left,rect.bottom-rect.top,SWP_NOACTIVATE);
    pumpMessages();
    require(wm.inputResource(center.x,center.y,false,std::nullopt,occluder,error),"covering input resource");
    const bool identified=uia.inputResource(center.x,center.y,false,target,actual,error);
    const bool clicked=uia.activateTarget(target,MouseButton::Right,false,error);
    const bool scrolled=uia.scrollTarget(target,0,-1,error);
    SetWindowPos(covering,HWND_NOTOPMOST,before.left,before.top,before.right-before.left,before.bottom-before.top,SWP_NOACTIVATE);
    require(identified && actual==expected && actual!=occluder,"occluded UIA target must retain actual GUI thread identity");
    require(!clicked && !scrolled,"occluded UIA coordinate fallback must refuse input to covering window");
    puts("PASS occluded UIA resource identity");
}
int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8); setDpiAware();
    CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    WNDCLASSW wc{}; wc.lpfnWndProc=receiver; wc.hInstance=GetModuleHandleW(nullptr); wc.lpszClassName=L"GsimMultiReceiver";
    RegisterClassW(&wc);
    std::promise<HWND> ready;
    auto future=ready.get_future();
    std::jthread windowThread([&](std::stop_token stop) {
        HWND window=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOPMOST,wc.lpszClassName,L"GSimmouse multi thread",WS_OVERLAPPEDWINDOW|WS_VISIBLE,720,100,270,200,nullptr,nullptr,wc.hInstance,nullptr);
        CreateWindowExW(0,L"BUTTON",L"GSimmouse multi button",WS_CHILD|WS_VISIBLE,40,70,170,35,window,nullptr,wc.hInstance,nullptr);
        ready.set_value(window);
        while (!stop.stop_requested()) { pumpMessages(); Sleep(2); }
        DestroyWindow(window);
    });
    HWND separateThread=future.get();
    HWND a=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOPMOST,wc.lpszClassName,L"GSimmouse multi A",WS_OVERLAPPEDWINDOW|WS_VISIBLE,80,100,270,200,nullptr,nullptr,wc.hInstance,nullptr);
    HWND b=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOPMOST,wc.lpszClassName,L"GSimmouse multi B",WS_OVERLAPPEDWINDOW|WS_VISIBLE,400,100,270,200,nullptr,nullptr,wc.hInstance,nullptr);
    int code=0;
    try {
        require(a && b && separateThread,"create windows"); pumpMessages();
        testArbiter(); puts("PASS FIFO arbiter");
        testAutoMouseTravel(); puts("PASS auto mouse spawn travel");
        testAnimationPixels(); puts("PASS rendered animation alpha and scale");
        testCursorAnimations(); puts("PASS cursor animation timing");
        testSwarmFlightTimeline(); puts("PASS swarm flights and complete drag timeline");
        testAutoMouseGroups(); puts("PASS auto mouse selection, lifecycle, limits, ties and held inputs");
        testAutoMouseInheritance(); puts("PASS automatic config inheritance and independent groups");
        if (argc>1) {
            testCli(argv[1],a); puts("PASS multi CLI"); testRuntime(argv[1],a,separateThread);
            testCli(argv[1],a,true); puts("PASS rendered cursors exclude every overlay from input");
            testSwarmRuntime(argv[1],a,b,separateThread);
            testAutoMouseCli(argv[1],a,b); puts("PASS auto mouse rendered routing and cancellation");
        }
        testPinnedDrag(a,b); puts("PASS pinned drag");
        testUiaIdentity(a,separateThread);
    }
    catch (const std::exception& e) { fprintf(stderr,"FAIL %s\n",e.what()); code=1; }
    DestroyWindow(a); DestroyWindow(b); return code;
}
