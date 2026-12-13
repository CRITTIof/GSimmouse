//! 原生接收窗口验证：不向真实应用发送输入，不使用系统级输入注入。
#include "backends.h"
#include "key_overlay.h"
#include "timeline.h"
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace {
struct Event { HWND window; UINT message; WPARAM vk; LPARAM flags; };
std::vector<Event> events;
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
LRESULT CALLBACK receiver(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (message==WM_KEYDOWN || message==WM_KEYUP || message==WM_SYSKEYDOWN || message==WM_SYSKEYUP) {
        events.push_back({hwnd,message,wp,lp});
        return 0;
    }
    return DefWindowProcW(hwnd,message,wp,lp);
}
Key key(const char* name) { Key result; require(parseKey(name,result),"parseKey"); return result; }

void testTimeline() {
    Script script;
    script.options.speed=2;
    Step down; down.kind=Step::Kind::KeyDown; down.key=key("Ctrl");
    Step press; press.kind=Step::Kind::KeyPress; press.key=key("C"); press.holdMs=240;
    Step up; up.kind=Step::Kind::KeyUp; up.key=down.key;
    script.steps={down,press,up};
    Timeline timeline; std::string error;
    require(timeline.build(script,12,34,{},error),"build timeline");
    const auto& actions=timeline.actions();
    require(actions.size()==4 && actions[0].key.code=="ControlLeft" && actions[1].key.code=="KeyC","chord ordering");
    require(actions[0].atMs==0 && actions[1].atMs==0 && actions[2].atMs==120 && actions[3].atMs==120,"scaled hold duration");
    require(actions[2].kind==ActionKind::KeyUp && actions[3].kind==ActionKind::KeyUp && timeline.durationMs()==120,"key release ordering");
    require(estimateDurationMs(script)==120,"duration estimate");
    require(keyText(key("A"),8)=="A" && keyText(key("A"),2).empty(),"CDP shift/control text");
    require(key("ControlRight").extended && key("NumpadEnter").location==3,"extended/numpad key mapping");
}

void testRouting(HWND first, HWND second) {
    WmBackend backend;
    std::string error;
    RECT a{},b{}; GetWindowRect(first,&a); GetWindowRect(second,&b);
    events.clear();
    require(backend.keyDown(key("ControlRight"),a.left+20,a.top+40,error),"right control down");
    require(backend.keyDown(key("A"),b.left+20,b.top+40,error),"pinned A down");
    require(backend.keyUp(key("A"),error) && backend.keyUp(key("ControlRight"),error),"key up");
    pumpMessages();
    require(events.size()==4,"four messages");
    for (const auto& event : events) require(event.window==first,"chord must stay in original receiver");
    require((events[0].flags & (1LL<<24))!=0 && ((events[0].flags>>16)&255)==0x1D,"scan and extended bits");
    require((events[3].flags & (3LL<<30))==(3LL<<30),"keyup transition bits");
    events.clear();
    require(backend.keyDown(key("Alt"),a.left+20,a.top+40,error) && backend.keyUp(key("Alt"),error),"Alt messages");
    pumpMessages();
    require(events.size()==2 && events[0].message==WM_SYSKEYDOWN && events[1].message==WM_SYSKEYUP,"system key messages");
}

void testOverlay() {
    const HWND foreground=GetForegroundWindow();
    KeyOverlay overlay; std::string error;
    require(overlay.initialize(52, 0.73, error),"initialize font overlay");
    require(!IsWindowVisible(overlay.hwnd()),"empty overlay hidden");
    require(overlay.update({key("Ctrl"),key("Shift"),key("A")},error),"render keycaps");
    require(IsWindowVisible(overlay.hwnd()),"pressed overlay visible");
    const auto style=GetWindowLongPtrW(overlay.hwnd(),GWL_EXSTYLE);
    const auto wanted=WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST;
    require((style&wanted)==wanted,"transparent no-activate topmost window");
    require((GetWindowLongPtrW(overlay.hwnd(),GWL_STYLE)&WS_CAPTION)==0,"no titlebar");
    require(GetForegroundWindow()==foreground,"overlay must preserve foreground");
    Sleep(80);
    RECT rectangle{}; GetWindowRect(overlay.hwnd(),&rectangle);
    const int width=rectangle.right-rectangle.left, height=rectangle.bottom-rectangle.top;
    Canvas capture;
    require(capture.create(width,height,error),"preview canvas");
    const HDC desktop=GetDC(nullptr);
    const bool copied=BitBlt(capture.dc(),0,0,width,height,desktop,rectangle.left,rectangle.top,SRCCOPY|CAPTUREBLT)!=0;
    ReleaseDC(nullptr,desktop);
    require(copied,"capture overlay preview");
    BITMAPFILEHEADER header{}; header.bfType=0x4D42; header.bfOffBits=sizeof(header)+sizeof(BITMAPINFOHEADER);
    header.bfSize=header.bfOffBits+width*height*4;
    BITMAPINFOHEADER info{}; info.biSize=sizeof(info); info.biWidth=width; info.biHeight=-height;
    info.biPlanes=1; info.biBitCount=32; info.biCompression=BI_RGB;
    std::ofstream preview("build/key-overlay-preview.bmp",std::ios::binary);
    preview.write(reinterpret_cast<const char*>(&header),sizeof(header));
    preview.write(reinterpret_cast<const char*>(&info),sizeof(info));
    preview.write(static_cast<const char*>(capture.bits()),width*height*4);
    const DWORD resources=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS);
    for (int i=0;i<150;++i) {
        require(overlay.update(i%2 ? std::vector<Key>{key("Ctrl"),key("Shift"),key("A")} : std::vector<Key>{key("Space")},error),"repeated key overlay update");
    }
    require(GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS)<=resources+4,"overlay must not leak GDI objects");
    require(overlay.update({},error) && !IsWindowVisible(overlay.hwnd()),"released overlay hidden");
}

void testProcess(const std::wstring& exe, const std::wstring& scriptPath, const char* mode, const char* backend) {
    const bool cancel=std::string(mode)=="cancel";
    const bool fail=std::string(mode)=="failure";
    std::ofstream file(scriptPath,std::ios::binary);
    file << "{\"version\":1,\"options\":{\"backend\":\"" << backend <<
        "\",\"keyboardWindow\":\"GSimmouse keyboard test receiver\"},\"steps\":["
        "{\"action\":\"keyDown\",\"key\":\"Ctrl\"},"
        "{\"action\":\"wait\",\"ms\":300},";
    // P1-9 之后越界坐标在解析层就被拒绝（此时尚未注入任何按键，退出码 2），不再能制造"运行中失败"。
    // 改用"重复按下 Ctrl"：script 校验层（检查脚本语义）同样会在注入前拒绝，退出码 2、零按键事件。
    if (fail) file << "{\"action\":\"keyDown\",\"key\":\"Ctrl\"},";
    file << "{\"action\":\"keyPress\",\"key\":\"A\",\"holdMs\":80},"
        "{\"action\":\"keyUp\",\"key\":\"Ctrl\"}]}";
    file.close();
    std::wstring command=L"\""+exe+L"\" run \""+scriptPath+L"\" --no-render";
    if (cancel) command+=L" --cancel-after 150";
    STARTUPINFOW startup{}; startup.cb=sizeof(startup);
    PROCESS_INFORMATION process{};
    events.clear();
    require(CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process)!=0,"start CLI process");
    const auto start=GetTickCount64();
    while (WaitForSingleObject(process.hProcess,0)==WAIT_TIMEOUT && GetTickCount64()-start<10000) {
        pumpMessages(); Sleep(5);
    }
    pumpMessages();
    DWORD exit=STILL_ACTIVE;
    GetExitCodeProcess(process.hProcess,&exit);
    if (exit==STILL_ACTIVE) TerminateProcess(process.hProcess,99);
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    require(exit==static_cast<DWORD>(cancel ? 130 : fail ? 2 : 0),"CLI exit code");
    if (fail) {
        // 校验期拒绝：语义错误的脚本必须在任何注入之前拦下，不能出现"只发了一半按键"的中间态。
        require(events.empty(),"invalid script must not inject any key");
    } else {
        require(events.size()==static_cast<std::size_t>(cancel ? 2 : 4),"CLI key event count");
        require(events.front().message==WM_KEYDOWN && events.front().vk==VK_CONTROL,"CLI initial keydown");
        require(events.back().message==WM_KEYUP && events.back().vk==VK_CONTROL,"CLI release held modifier on every exit");
    }
}
}

int wmain(int argc,wchar_t** argv) {
    if (argc!=2) return 2;
    setDpiAware();
    WNDCLASSW wc{}; wc.lpfnWndProc=receiver; wc.hInstance=GetModuleHandleW(nullptr); wc.lpszClassName=L"GSimmouseKeyboardTest";
    RegisterClassW(&wc);
    HWND first=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOPMOST,wc.lpszClassName,L"GSimmouse keyboard test receiver",WS_OVERLAPPEDWINDOW,80,80,300,180,nullptr,nullptr,wc.hInstance,nullptr);
    HWND second=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOPMOST,wc.lpszClassName,L"GSimmouse other receiver",WS_OVERLAPPEDWINDOW,420,80,300,180,nullptr,nullptr,wc.hInstance,nullptr);
    ShowWindow(first,SW_SHOWNOACTIVATE); ShowWindow(second,SW_SHOWNOACTIVATE); pumpMessages();
    wchar_t temp[MAX_PATH]{}; GetTempPathW(MAX_PATH,temp);
    const std::wstring path=std::wstring(temp)+L"gsim-keyboard-"+std::to_wstring(GetCurrentProcessId())+L".json";
    int result=0;
    POINT before{}; GetCursorPos(&before);
    const auto initialInput=lastInputTick();
    try {
        testTimeline(); testRouting(first,second); testOverlay();
        for (const char* backend : {"wm","uia"}) for (const char* mode : {"normal","cancel","failure"}) testProcess(argv[1],path,mode,backend);
        POINT after{}; GetCursorPos(&after);
        if (initialInput==lastInputTick()) require(before.x==after.x && before.y==after.y,"system cursor unchanged without real user input");
        else std::puts("NOTE: real user input detected; cursor position comparison skipped");
        std::puts("PASS: timeline, routing, overlay, wm/uia normal/cancel/failure");
    } catch (const std::exception& e) { std::printf("FAIL: %s\n",e.what()); result=1; }
    DeleteFileW(path.c_str()); DestroyWindow(second); DestroyWindow(first);
    return result;
}
