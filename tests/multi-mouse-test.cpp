#include "backends.h"
#include "multi_mouse.h"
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
int runScript(const std::string& exe, const std::string& json, const char* flags="", bool render=false) {
    std::ofstream("build/multi-runtime.json",std::ios::binary) << json;
    std::wstring command=utf8ToWide("\""+exe+"\" run build/multi-runtime.json "+(render?"":"--no-render ")+flags);
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES),nullptr,TRUE};
    HANDLE log=CreateFileW(L"build/multi-child.log",GENERIC_WRITE,FILE_SHARE_READ,&attributes,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    STARTUPINFOW si{}; si.cb=sizeof(si); si.dwFlags=STARTF_USESTDHANDLES; si.hStdOutput=log; si.hStdError=log;
    PROCESS_INFORMATION pi{};
    require(CreateProcessW(nullptr,command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi)!=0,"start CLI");
    const ULONGLONG deadline=GetTickCount64()+10000;
    struct OverlayCheck { DWORD process; int count=0; bool valid=true; };
    int maximum=0;
    while (WaitForSingleObject(pi.hProcess,5)==WAIT_TIMEOUT && GetTickCount64()<deadline) {
        pumpMessages();
        if (render) {
            OverlayCheck check{pi.dwProcessId};
            EnumWindows([](HWND window, LPARAM parameter)->BOOL {
                auto& check=*reinterpret_cast<OverlayCheck*>(parameter);
                DWORD process=0; GetWindowThreadProcessId(window,&process);
                if (process!=check.process || !IsWindowVisible(window)) return TRUE;
                ++check.count;
                const auto style=GetWindowLongPtrW(window,GWL_EXSTYLE);
                const DWORD expected=WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_LAYERED|WS_EX_TOPMOST;
                check.valid=check.valid && (style&expected)==expected && !(GetWindowLongPtrW(window,GWL_STYLE)&WS_CAPTION);
                return TRUE;
            },reinterpret_cast<LPARAM>(&check));
            require(check.valid,"every cursor overlay must be transparent, topmost and non-activating");
            maximum=std::max(maximum,check.count);
        }
    }
    DWORD code=999;
    if (WaitForSingleObject(pi.hProcess,0)!=WAIT_OBJECT_0) { TerminateProcess(pi.hProcess,99); }
    GetExitCodeProcess(pi.hProcess,&code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(log); pumpMessages();
    // PostMessage 的接收线程可能晚于发送进程退出才获得调度。
    const ULONGLONG drainUntil=GetTickCount64()+40;
    while (GetTickCount64()<drainUntil) { pumpMessages(); Sleep(2); }
    if (render) require(maximum>=2,"two visible cursor overlays must coexist");
    return static_cast<int>(code);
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
        if (argc>1) {
            testCli(argv[1],a); puts("PASS multi CLI"); testRuntime(argv[1],a,separateThread);
            testCli(argv[1],a,true); puts("PASS rendered cursors exclude every overlay from input");
        }
        testPinnedDrag(a,b); puts("PASS pinned drag");
        testUiaIdentity(a,separateThread);
    }
    catch (const std::exception& e) { fprintf(stderr,"FAIL %s\n",e.what()); code=1; }
    DestroyWindow(a); DestroyWindow(b); return code;
}
