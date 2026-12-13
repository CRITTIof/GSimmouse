#include "backends.h"

#include <windows.h>
#include <ole2.h>
#include <processthreadsapi.h>
#include <securitybaseapi.h>
#include <winhttp.h>
// UIAutomationClient.h 必须在 windows.h/ole2.h 之后包含；不要再包含 UIAutomation.h，
// 否则 C++ 下会出现同名接口的重复定义。
#include <UIAutomationClient.h>
#include <oleauto.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <thread>
#include <vector>

#include "json.h"
#include "win32.h"

namespace {

constexpr UINT kWmMouseMove = 0x0200;
constexpr UINT kWmLButtonDown = 0x0201;
constexpr UINT kWmLButtonUp = 0x0202;
constexpr UINT kWmLButtonDblClk = 0x0203;
constexpr UINT kWmRButtonDown = 0x0204;
constexpr UINT kWmRButtonUp = 0x0205;
constexpr UINT kWmRButtonDblClk = 0x0206;
constexpr UINT kWmMButtonDown = 0x0207;
constexpr UINT kWmMButtonUp = 0x0208;
constexpr UINT kWmMButtonDblClk = 0x0209;
constexpr UINT kWmMouseWheel = 0x020A;
constexpr UINT kWmMouseHWheel = 0x020E;

constexpr int kMkLButton = 0x0001;
constexpr int kMkRButton = 0x0002;
constexpr int kMkMButton = 0x0010;
constexpr int kWheelDelta = 120;

LPARAM makeLParam(int x, int y) {
    return static_cast<LPARAM>(((y & 0xFFFF) << 16) | (x & 0xFFFF));
}

int keyState(MouseButton button) {
    switch (button) {
        case MouseButton::Left: return kMkLButton;
        case MouseButton::Right: return kMkRButton;
        case MouseButton::Middle: return kMkMButton;
    }
    return kMkLButton;
}

UINT downMessage(MouseButton button, bool multiClick) {
    switch (button) {
        case MouseButton::Left: return multiClick ? kWmLButtonDblClk : kWmLButtonDown;
        case MouseButton::Right: return multiClick ? kWmRButtonDblClk : kWmRButtonDown;
        case MouseButton::Middle: return multiClick ? kWmMButtonDblClk : kWmMButtonDown;
    }
    return kWmLButtonDown;
}

UINT upMessage(MouseButton button) {
    switch (button) {
        case MouseButton::Left: return kWmLButtonUp;
        case MouseButton::Right: return kWmRButtonUp;
        case MouseButton::Middle: return kWmMButtonUp;
    }
    return kWmLButtonUp;
}

bool tokenElevated(HANDLE process) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const bool ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation),
                                        &size) != 0;
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

// 当前进程是否提权：每个进程只查一次。
bool currentProcessElevated() {
    static const bool elevated = tokenElevated(GetCurrentProcess());
    return elevated;
}

// 每个输入事件原本都要 GetClassNameW + OpenProcess + OpenProcessToken + 两次
// GetTokenInformation，鼠标移动时每秒上千次。这里按 (hwnd, pid) 缓存分类结果，
// 窗口句柄被回收给同一进程内的新窗口时才会读到过期值（后果只是错误提示可能不精确）。
struct TargetClassification {
    HWND hwnd = nullptr;
    DWORD processId = 0;
    bool chrome = false;
    bool higherPrivilege = false;
};

constexpr std::size_t kTargetCacheSize = 32;
TargetClassification g_targetCache[kTargetCacheSize];
std::size_t g_targetCacheCursor = 0;

bool targetCacheEnabled() {
    static const bool enabled = GetEnvironmentVariableW(L"GSIM_NOCACHE", nullptr, 0) == 0;
    return enabled;
}

void classifyTarget(HWND hwnd, bool& chrome, bool& higherPrivilege) {
    DWORD processId = 0;
    GetWindowThreadProcessId(hwnd, &processId);
    for (const TargetClassification& entry : g_targetCache) {
        if (!targetCacheEnabled()) break;
        if (entry.hwnd == hwnd && entry.processId == processId) {
            chrome = entry.chrome;
            higherPrivilege = entry.higherPrivilege;
            return;
        }
    }
    wchar_t className[256] = {};
    GetClassNameW(hwnd, className, 255);
    chrome = std::wcsncmp(className, L"Chrome_WidgetWin", 16) == 0;
    higherPrivilege = false;
    if (processId != 0 && !currentProcessElevated()) {
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
        if (process != nullptr) {
            higherPrivilege = tokenElevated(process);
            CloseHandle(process);
        }
    }
    if (targetCacheEnabled()) {
        g_targetCache[g_targetCacheCursor % kTargetCacheSize] =
            TargetClassification{hwnd, processId, chrome, higherPrivilege};
        ++g_targetCacheCursor;
    }
}

std::string jsonEscape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (unsigned char c : text) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

}  // namespace

BackendFailureKind classifyBackendError(const std::string& error) {
    if (error.empty()) return BackendFailureKind::None;
    if (error.find("权限") != std::string::npos || error.find("UIPI") != std::string::npos)
        return BackendFailureKind::PermissionDenied;
    if (error.find("不支持") != std::string::npos || error.find("physical") != std::string::npos)
        return BackendFailureKind::Unsupported;
    if (error.find("可能已生效") != std::string::npos || error.find("可能已发送") != std::string::npos ||
        error.find("可能已经发送") != std::string::npos)
        return BackendFailureKind::PossiblySent;
    if (error.find("WebSocket") != std::string::npos || error.find("CDP") != std::string::npos ||
        error.find("连接") != std::string::npos || error.find("WinHttp") != std::string::npos)
        return BackendFailureKind::Transport;
    if (error.find("窗口") != std::string::npos || error.find("目标") != std::string::npos ||
        error.find("元素") != std::string::npos || error.find("页面") != std::string::npos)
        return BackendFailureKind::TargetUnavailable;
    return BackendFailureKind::Transport;
}

void WmBackend::excludeWindow(HWND hwnd) {
    if (hwnd != nullptr) {
        excluded_.insert(hwnd);
    }
}

bool WmBackend::inputResource(int x, int y, bool keyboard,
                              const std::optional<TargetSelector>&,
                              std::string& resource, std::string& error) {
    HWND hwnd = nullptr;
    if (keyboard && !keyTargets_.empty()) {
        const auto& pinned = keyTargets_.begin()->second;
        DWORD process = 0;
        if (!IsWindow(pinned.hwnd) || GetWindowThreadProcessId(pinned.hwnd,&process)!=pinned.thread || process!=pinned.process) {
            error = "原键盘窗口已失效"; return false;
        }
        hwnd = pinned.hwnd;
    } else if (keyboard && !keyboardWindow_.empty()) {
        hwnd = findWindowByTitle(keyboardWindow_);
        if (!hwnd) { error = "未找到键盘接收窗口：" + keyboardWindow_; return false; }
    } else if (!resolve(x,y,hwnd,error)) return false;
    DWORD process = 0;
    const DWORD thread = GetWindowThreadProcessId(hwnd,&process);
    if (!thread || !process) { error = "无法取得目标窗口身份"; return false; }
    resource = "win:" + std::to_string(process) + ":" + std::to_string(thread);
    return true;
}

bool UiaBackend::inputResource(int x, int y, bool keyboard,
                               const std::optional<TargetSelector>& target,
                               std::string& resource, std::string& error) {
    if (!keyboard && target) {
        void* raw=nullptr;
        if (!findElement(*target,&raw,error)) return false;
        auto* element=static_cast<IUIAutomationElement*>(raw);
        IUIAutomationTreeWalker* walker=nullptr;
        static_cast<IUIAutomation*>(automation_)->get_ControlViewWalker(&walker);
        HWND hwnd=nullptr;
        // 无 HWND 的逻辑控件沿 UIA 树寻找原生宿主，不能按屏幕遮挡关系推断。
        for (int depth=0;element && depth<64;++depth) {
            UIA_HWND native=nullptr;
            if (SUCCEEDED(element->get_CurrentNativeWindowHandle(&native)) && native) {
                hwnd=reinterpret_cast<HWND>(native); break;
            }
            IUIAutomationElement* parent=nullptr;
            if (walker) walker->GetParentElement(element,&parent);
            element->Release(); element=parent;
        }
        if (element) element->Release();
        if (walker) walker->Release();
        DWORD process=0;
        const DWORD thread=hwnd ? GetWindowThreadProcessId(hwnd,&process) : 0;
        if (!thread || !process) { error="无法确定 UIA 目标的原生窗口身份"; return false; }
        resource="win:"+std::to_string(process)+":"+std::to_string(thread);
        return true;
    }
    return coordinates_.inputResource(x,y,keyboard,std::nullopt,resource,error);
}

bool WmBackend::keyDown(const Key& key, int x, int y, std::string& error) {
    if (keyTargets_.count(key.code)) { error = "按键已按下：" + key.code; return false; }
    HWND hwnd = nullptr;
    if (!keyTargets_.empty()) {
        const auto& pinned = keyTargets_.begin()->second;
        DWORD process = 0;
        if (!IsWindow(pinned.hwnd) || GetWindowThreadProcessId(pinned.hwnd, &process) != pinned.thread || process != pinned.process) {
            error = "按住按键的原接收窗口已失效"; return false;
        }
        hwnd = pinned.hwnd;
    } else {
        if (keyboardWindow_.empty()) {
            if (!resolve(x,y,hwnd,error)) return false;
        } else {
            hwnd = findWindowByTitle(keyboardWindow_);
            if (!hwnd) { error = "未找到键盘接收窗口：" + keyboardWindow_; return false; }
        }
        const HWND root = GetAncestor(hwnd, GA_ROOT);
        GUITHREADINFO info{}; info.cbSize = sizeof(info);
        if (GetGUIThreadInfo(GetWindowThreadProcessId(root, nullptr), &info) && info.hwndFocus &&
            GetAncestor(info.hwndFocus, GA_ROOT) == root) hwnd = info.hwndFocus;
    }
    const HWND root = GetAncestor(hwnd, GA_ROOT);
    if (excluded_.count(hwnd) || excluded_.count(root) || !IsWindowVisible(hwnd) ||
        !IsWindowEnabled(hwnd) || IsIconic(root)) {
        error = "键盘接收窗口不可用、为覆盖层或权限不足"; return false;
    }
    bool chromeTarget = false;
    bool higherPrivilege = false;
    classifyTarget(hwnd, chromeTarget, higherPrivilege);
    bool rootChrome = false;
    bool rootHigherPrivilege = false;
    classifyTarget(root, rootChrome, rootHigherPrivilege);
    chromeTarget = rootChrome;
    if (higherPrivilege) {
        error = "键盘接收窗口不可用、为覆盖层或权限不足"; return false;
    }
    if (chromeTarget) {
        error = "Chromium 键盘输入请使用 cdp 后端"; return false;
    }
    bool alt = key.modifier == 1;
    for (const auto& [code, destination] : keyTargets_) {
        Key held; if (parseKey(code, held) && held.modifier == 1) alt = true;
        (void)destination;
    }
    // Ctrl+Alt 组合按普通键消息处理，F10/Alt 按系统键消息处理。
    bool control = key.modifier == 2;
    for (const auto& [code, destination] : keyTargets_) {
        Key held; if (parseKey(code, held) && held.modifier == 2) control = true;
        (void)destination;
    }
    DWORD process=0;
    const DWORD thread=GetWindowThreadProcessId(hwnd,&process);
    const bool system=(alt && !control) || key.vk==VK_F10;
    const LPARAM flags = 1 | (static_cast<LPARAM>(key.scan)<<16) |
        (key.extended ? (1LL<<24) : 0) | (alt && system && key.modifier!=1 ? (1LL<<29) : 0);
    // 与 keyUp 的"成功才改状态"保持一致：先投递按键消息，成功后才登记 keyTargets_。
    // 失败时保持"未按下"，重复按下不会被误判为已按下，keyUp 也不会补发从未 down 过的 up。
    if (!post(hwnd,system ? WM_SYSKEYDOWN : WM_KEYDOWN,key.vk,flags,error)) return false;
    keyTargets_.emplace(key.code, KeyDestination{hwnd,thread,process,system});
    return true;
}

bool WmBackend::keyUp(const Key& key, std::string& error) {
    const auto found=keyTargets_.find(key.code);
    if (found==keyTargets_.end()) return true;
    const auto destination=found->second;
    DWORD process=0;
    if (!IsWindow(destination.hwnd) || GetWindowThreadProcessId(destination.hwnd,&process)!=destination.thread || process!=destination.process) {
        keyTargets_.erase(found);
        error = "抬键失败：原接收窗口已销毁"; return false;
    }
    bool alt=false;
    for (const auto& [code, target] : keyTargets_) {
        Key held; if (parseKey(code,held) && held.modifier==1) alt=true;
        (void)target;
    }
    const LPARAM flags=1 | (static_cast<LPARAM>(key.scan)<<16) |
        (key.extended ? (1LL<<24) : 0) | (destination.system && alt ? (1LL<<29) : 0) |
        (1LL<<30) | (1LL<<31);
    if (!post(destination.hwnd,destination.system ? WM_SYSKEYUP : WM_KEYUP,key.vk,flags,error)) return false;
    keyTargets_.erase(found);
    return true;
}

bool WmBackend::resolve(int x, int y, HWND& hwnd, std::string& error) {
    if (mouseTarget_) {
        DWORD process=0;
        if (!IsWindow(mouseTarget_->hwnd) ||
            GetWindowThreadProcessId(mouseTarget_->hwnd,&process)!=mouseTarget_->thread || process!=mouseTarget_->process) {
            error = "原鼠标接收窗口已失效"; return false;
        }
        hwnd=mouseTarget_->hwnd;
        return true;
    }
    POINT point{x, y};
    hwnd = WindowFromPoint(point);
    if (hwnd == nullptr) {
        error = "(" + std::to_string(x) + ", " + std::to_string(y) + ") 处没有可接收输入的窗口";
        return false;
    }
    if (excluded_.count(hwnd) != 0) {
        error = "该位置只有 GSimmouse 覆盖层";
        return false;
    }
    if (!IsWindowVisible(hwnd)) {
        error = "目标窗口不可见";
        return false;
    }
    if (IsIconic(hwnd)) {
        error = "目标窗口已最小化（本工具不会还原窗口，因为那会抢焦点）";
        return false;
    }
    if (!IsWindowEnabled(hwnd)) {
        error = "目标窗口处于禁用状态";
        return false;
    }
    bool chromeTarget = false;
    bool higherPrivilege = false;
    classifyTarget(hwnd, chromeTarget, higherPrivilege);
    if (chromeTarget) {
        error = "Chromium 内核不响应合成的鼠标消息；浏览器请使用 cdp 后端";
        return false;
    }
    if (higherPrivilege) {
        error = "目标以管理员权限运行，当前进程权限不足；请以相同权限启动";
        return false;
    }
    return true;
}

bool WmBackend::post(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam,
                     std::string& error) {
    if (PostMessageW(hwnd, message, wparam, lparam) == 0) {
        const DWORD code = GetLastError();
        if (code == ERROR_ACCESS_DENIED) {
            wchar_t cls[64]{};
            GetClassNameW(hwnd, cls, 64);
            error = "PostMessage 被 UIPI 拦截（目标权限更高，hwnd=" + std::to_string((unsigned long long)hwnd) +
                " class=" + wideToUtf8(cls) + "）";
        } else {
            error = "PostMessage 失败（错误码 " + std::to_string(code) + "）";
        }
        return false;
    }
    return true;
}

bool WmBackend::move(int x, int y, unsigned buttons, std::string& error) {
    mouseX_=x; mouseY_=y;
    HWND hwnd = nullptr;
    if (!resolve(x, y, hwnd, error)) {
        return false;
    }
    POINT client{x, y};
    if (ScreenToClient(hwnd, &client) == 0) {
        error = "ScreenToClient 失败";
        return false;
    }
    return post(hwnd, kWmMouseMove, static_cast<WPARAM>(buttons),
                makeLParam(client.x, client.y), error);
}

bool WmBackend::moveWindow(const std::string& title, int x, int y, unsigned buttons,
                           std::string& error) {
    HWND hwnd = findWindowByTitle(title);
    if (hwnd == nullptr) {
        error = "找不到标题包含 \"" + title + "\" 的窗口";
        return false;
    }
    if (excluded_.count(hwnd) != 0) {
        error = "目标窗口被 --exclude-window 排除";
        return false;
    }
    POINT client{x, y};
    if (ScreenToClient(hwnd, &client) == 0) {
        error = "ScreenToClient 失败";
        return false;
    }
    return post(hwnd, kWmMouseMove, static_cast<WPARAM>(buttons),
                makeLParam(client.x, client.y), error);
}

bool WmBackend::buttonDown(int x, int y, MouseButton button, bool multiClick,
                           std::string& error) {
    mouseX_=x; mouseY_=y;
    HWND hwnd = nullptr;
    if (!resolve(x, y, hwnd, error)) {
        return false;
    }
    POINT client{x, y};
    if (ScreenToClient(hwnd, &client) == 0) {
        error = "ScreenToClient 失败";
        return false;
    }
    if (mouseButtons_ & keyState(button)) { error = "鼠标按钮已按下"; return false; }
    DWORD process=0;
    const DWORD thread=GetWindowThreadProcessId(hwnd,&process);
    // down 消息的 wParam 必须带上本次按钮位，但内部状态只能在这条消息投递成功后提交：
    // 否则 post 失败时 mouseButtons_/mouseTarget_ 会永久认为"已按下"，后续同类按下被误拒，
    // 退出清理还会为一个从未发出的 down 补发 up。
    const unsigned pressed = mouseButtons_ | static_cast<unsigned>(keyState(button));
    if (!post(hwnd, downMessage(button, multiClick), static_cast<WPARAM>(pressed),
              makeLParam(client.x, client.y), error)) return false;
    mouseTarget_=KeyDestination{hwnd,thread,process,false};
    mouseButtons_ = pressed;
    return true;
}

bool WmBackend::buttonUp(int x, int y, MouseButton button, std::string& error) {
    mouseX_=x; mouseY_=y;
    if (!(mouseButtons_ & keyState(button))) return true;
    HWND hwnd = nullptr;
    if (!resolve(x, y, hwnd, error)) {
        return false;
    }
    POINT client{x, y};
    if (ScreenToClient(hwnd, &client) == 0) {
        error = "ScreenToClient 失败";
        return false;
    }
    const unsigned remaining = mouseButtons_ & ~static_cast<unsigned>(keyState(button));
    if (!post(hwnd, upMessage(button), remaining, makeLParam(client.x, client.y), error)) return false;
    mouseButtons_=remaining;
    if (!mouseButtons_) mouseTarget_.reset();
    return true;
}

bool WmBackend::releasePendingMouse(std::string& error) {
    bool ok=true;
    for (auto button : {MouseButton::Middle,MouseButton::Right,MouseButton::Left})
        if ((mouseButtons_ & keyState(button)) && !buttonUp(mouseX_,mouseY_,button,error)) ok=false;
    return ok;
}

bool WmBackend::scroll(int x, int y, int deltaX, int deltaY, std::string& error) {
    HWND hwnd = nullptr;
    if (!resolve(x, y, hwnd, error)) {
        return false;
    }
    // 滚轮消息的 lParam 是屏幕坐标，不是客户区坐标。
    const LPARAM lparam = makeLParam(x, y);
    if (deltaY != 0) {
        const WPARAM wparam =
            static_cast<WPARAM>(((deltaY * kWheelDelta) & 0xFFFF) << 16);
        if (!post(hwnd, kWmMouseWheel, wparam, lparam, error)) {
            return false;
        }
    }
    if (deltaX != 0) {
        const WPARAM wparam =
            static_cast<WPARAM>(((deltaX * kWheelDelta) & 0xFFFF) << 16);
        if (!post(hwnd, kWmMouseHWheel, wparam, lparam, error)) {
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// UIA
// ---------------------------------------------------------------------------

UiaBackend::UiaBackend() {
    IUIAutomation* automation = nullptr;
    const HRESULT hr = CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                        __uuidof(IUIAutomation),
                                        reinterpret_cast<void**>(&automation));
    automation_ = SUCCEEDED(hr) ? automation : nullptr;
}

UiaBackend::~UiaBackend() {
    if (automation_ != nullptr) {
        static_cast<IUIAutomation*>(automation_)->Release();
        automation_ = nullptr;
    }
}

bool UiaBackend::findElement(const TargetSelector& target, void** element, std::string& error) {
    *element = nullptr;
    if (automation_ == nullptr) {
        error = "UI Automation 初始化失败";
        return false;
    }
    auto* automation = static_cast<IUIAutomation*>(automation_);

    IUIAutomationElement* root = nullptr;
    if (!target.window.empty()) {
        HWND window = findWindowByTitle(target.window);
        if (window == nullptr) {
            error = "没有标题包含「" + target.window + "」的窗口";
            return false;
        }
        if (FAILED(automation->ElementFromHandle(window, &root)) || root == nullptr) {
            error = "无法获取目标窗口的 UIA 元素";
            return false;
        }
    } else if (FAILED(automation->GetRootElement(&root)) || root == nullptr) {
        error = "无法获取桌面 UIA 根元素";
        return false;
    }

    const PROPERTYID propertyId =
        target.by == TargetBy::AutomationId ? UIA_AutomationIdPropertyId : UIA_NamePropertyId;
    const std::wstring wide = utf8ToWide(target.value);
    VARIANT value;
    VariantInit(&value);
    value.vt = VT_BSTR;
    value.bstrVal = SysAllocString(wide.c_str());

    IUIAutomationCondition* condition = nullptr;
    const HRESULT conditionResult =
        automation->CreatePropertyCondition(propertyId, value, &condition);
    VariantClear(&value);
    if (FAILED(conditionResult) || condition == nullptr) {
        root->Release();
        error = "创建 UIA 查询条件失败";
        return false;
    }

    IUIAutomationElement* found = nullptr;
    const HRESULT findResult =
        root->FindFirst(TreeScope_Descendants, condition, &found);
    condition->Release();
    root->Release();

    if (FAILED(findResult) || found == nullptr) {
        error = "未找到 " + std::string(target.by == TargetBy::AutomationId ? "automationId"
                                                                          : "name") +
                "=\"" + target.value + "\" 的元素";
        return false;
    }

    *element = found;
    return true;
}

bool UiaBackend::elementCenter(void* element, PointI& point, std::string& error) {
    RECT bounds{};
    auto* automationElement = static_cast<IUIAutomationElement*>(element);
    if (FAILED(automationElement->get_CurrentBoundingRectangle(&bounds))) {
        error = "无法读取元素位置";
        return false;
    }
    if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) {
        error = "元素没有可见区域";
        return false;
    }
    point.x = bounds.left + (bounds.right - bounds.left) / 2;
    point.y = bounds.top + (bounds.bottom - bounds.top) / 2;
    return true;
}

bool UiaBackend::resolveTarget(const TargetSelector& target, PointI& point, std::string& detail) {
    void* element = nullptr;
    std::string error;
    if (!findElement(target, &element, error)) {
        detail = error;
        return false;
    }
    const bool ok = elementCenter(element, point, error);
    static_cast<IUIAutomationElement*>(element)->Release();
    if (!ok) {
        detail = error;
        return false;
    }
    detail = "已定位元素";
    return true;
}

bool UiaBackend::activateTarget(const TargetSelector& target, MouseButton button,
                                bool multiClick, std::string& error) {
    void* element = nullptr;
    if (!findElement(target, &element, error)) {
        return false;
    }
    auto* automationElement = static_cast<IUIAutomationElement*>(element);
    PointI center;
    if (!elementCenter(element, center, error)) {
        automationElement->Release();
        return false;
    }

    // 左键单击优先走 InvokePattern：不产生鼠标消息，元素被遮挡也能触发。
    if (button == MouseButton::Left && !multiClick) {
        IUnknown* pattern = nullptr;
        if (SUCCEEDED(automationElement->GetCurrentPattern(UIA_InvokePatternId, &pattern)) &&
            pattern != nullptr) {
            IUIAutomationInvokePattern* invoke = nullptr;
            if (SUCCEEDED(pattern->QueryInterface(IID_PPV_ARGS(&invoke))) && invoke != nullptr) {
                const HRESULT hr = invoke->Invoke();
                invoke->Release();
                pattern->Release();
                automationElement->Release();
                if (SUCCEEDED(hr)) {
                    return true;
                }
                return false;
            }
            pattern->Release();
        }
    }

    const bool visible=coordinateTargetVisible(element,center,error);
    automationElement->Release();
    if (!visible) return false;

    // 右键 / 连击没有对应模式，退回元素中心坐标注入。
    if (!coordinates_.buttonDown(center.x, center.y, button, multiClick, error)) {
        return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    return coordinates_.buttonUp(center.x, center.y, button, error);
}

bool UiaBackend::scrollTarget(const TargetSelector& target, int deltaX, int deltaY,
                              std::string& error) {
    void* element = nullptr;
    if (!findElement(target, &element, error)) {
        return false;
    }
    PointI center;
    const bool ok = elementCenter(element, center, error) && coordinateTargetVisible(element,center,error);
    static_cast<IUIAutomationElement*>(element)->Release();
    if (!ok) {
        return false;
    }
    return coordinates_.scroll(center.x, center.y, deltaX, deltaY, error);
}

bool UiaBackend::coordinateTargetVisible(void* raw, const PointI& point, std::string& error) {
    auto* automation=static_cast<IUIAutomation*>(automation_);
    IUIAutomationElement* hit=nullptr;
    IUIAutomationTreeWalker* walker=nullptr;
    automation->ElementFromPoint(POINT{point.x,point.y},&hit);
    automation->get_ControlViewWalker(&walker);
    bool matches=false;
    for (int depth=0;hit && depth<64;++depth) {
        BOOL same=FALSE;
        if (SUCCEEDED(automation->CompareElements(static_cast<IUIAutomationElement*>(raw),hit,&same)) && same) { matches=true; break; }
        IUIAutomationElement* parent=nullptr;
        if (walker) walker->GetParentElement(hit,&parent);
        hit->Release(); hit=parent;
    }
    if (hit) hit->Release();
    if (walker) walker->Release();
    if (!matches) error="UIA 元素中心被遮挡，拒绝向其他控件发送坐标输入";
    return matches;
}

// ---------------------------------------------------------------------------
// CDP
// ---------------------------------------------------------------------------

namespace {

std::string httpGet(int port, const std::string& path, std::string& error) {
    HINTERNET session = WinHttpOpen(L"GSimmouseCpp/0.2", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) {
        error = "WinHttpOpen 失败";
        return {};
    }
    WinHttpSetTimeouts(session, 2000, 2000, 2000, 2000);

    HINTERNET connection =
        WinHttpConnect(session, L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0);
    if (connection == nullptr) {
        WinHttpCloseHandle(session);
        error = "无法连接本地调试端口 " + std::to_string(port);
        return {};
    }

    const std::wstring widePath = utf8ToWide(path);
    HINTERNET request = WinHttpOpenRequest(connection, L"GET", widePath.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (request == nullptr) {
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        error = "WinHttpOpenRequest 失败";
        return {};
    }

    std::string body;
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        error = "无法访问 http://127.0.0.1:" + std::to_string(port) + "/json/list";
    } else {
        char buffer[8192];
        DWORD read = 0;
        while (WinHttpReadData(request, buffer, sizeof(buffer), &read) && read > 0) {
            body.append(buffer, read);
        }
    }

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return body;
}

struct WsEndpoint {
    std::wstring host;
    int port = 80;
    std::wstring path;
};

bool parseWsUrl(const std::string& url, WsEndpoint& out) {
    if (url.rfind("ws://", 0) != 0) {
        return false;
    }
    const std::string rest = url.substr(5);
    const std::size_t slash = rest.find('/');
    const std::string authority = rest.substr(0, slash);
    const std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
    const std::size_t colon = authority.find(':');
    const std::string host = authority.substr(0, colon);
    out.host = utf8ToWide(host);
    out.port = colon == std::string::npos ? 80 : std::atoi(authority.c_str() + colon + 1);
    out.path = utf8ToWide(path);
    return !out.host.empty();
}

}  // namespace

struct CdpBackend::Impl {
    HINTERNET websocket = nullptr;
    HINTERNET session = nullptr;
    int nextId = 1;

    bool connect(const WsEndpoint& endpoint, std::string& error) {
        session = WinHttpOpen(L"GSimmouseCpp/0.2", WINHTTP_ACCESS_TYPE_NO_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session == nullptr) {
            error = "WinHttpOpen 失败";
            return false;
        }
        WinHttpSetTimeouts(session, 3000, 3000, 3000, 3000);

        HINTERNET connection = WinHttpConnect(session, endpoint.host.c_str(),
                                              static_cast<INTERNET_PORT>(endpoint.port), 0);
        if (connection == nullptr) {
            error = "无法连接 CDP WebSocket";
            return false;
        }

        HINTERNET request = WinHttpOpenRequest(connection, L"GET", endpoint.path.c_str(),
                                               nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        if (request == nullptr) {
            WinHttpCloseHandle(connection);
            error = "WinHttpOpenRequest 失败";
            return false;
        }

        if (!WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) ||
            !WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, nullptr)) {
            WinHttpCloseHandle(request);
            WinHttpCloseHandle(connection);
            error = "CDP WebSocket 升级失败";
            return false;
        }

        websocket = WinHttpWebSocketCompleteUpgrade(request, 0);
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        if (websocket == nullptr) {
            error = "CDP WebSocket 握手失败";
            return false;
        }
        return true;
    }

    std::vector<char> receiveBuffer_;

    bool sendText(const std::string& text, std::string& error) {
        if (websocket == nullptr) {
            error = "CDP 连接已关闭";
            return false;
        }
        const DWORD result = WinHttpWebSocketSend(
            websocket, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
            const_cast<char*>(text.data()), static_cast<DWORD>(text.size()));
        if (result != ERROR_SUCCESS) {
            error = "WebSocket 发送失败（" + std::to_string(result) + "）";
            return false;
        }
        return true;
    }

    bool receiveMessage(std::string& message, std::string& error) {
        if (websocket == nullptr) {
            error = "CDP 连接已关闭";
            return false;
        }
        message.clear();
        if (receiveBuffer_.empty()) receiveBuffer_.resize(64 * 1024);
        std::vector<char>& buffer = receiveBuffer_;
        while (true) {
            DWORD read = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE type = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
            const DWORD result = WinHttpWebSocketReceive(websocket, buffer.data(),
                                                         static_cast<DWORD>(buffer.size()),
                                                         &read, &type);
            if (result != ERROR_SUCCESS) {
                error = "WebSocket 接收失败（" + std::to_string(result) + "）";
                return false;
            }
            message.append(buffer.data(), read);
            if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
                return true;
            }
            if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
                error = "CDP 连接已关闭";
                return false;
            }
        }
    }

    bool call(const std::string& method, const std::string& params, gjson::Value& result,
              std::string& error) {
        const int id = nextId++;
        const std::string message = "{\"id\":" + std::to_string(id) + ",\"method\":\"" +
                                    method + "\",\"params\":" + params + "}";
        if (!sendText(message, error)) {
            return false;
        }
        while (true) {
            std::string response;
            if (!receiveMessage(response, error)) {
                return false;
            }
            gjson::Value document;
            std::string parseError;
            if (!gjson::Parser(response).parse(document, parseError)) {
                continue;
            }
            const gjson::Value* responseId = document.find("id");
            if (responseId == nullptr || responseId->kind != gjson::Value::Kind::Number ||
                static_cast<int>(responseId->number) != id) {
                continue;  // 事件或其它命令的响应
            }
            if (const gjson::Value* responseError = document.find("error")) {
                const gjson::Value* text = responseError->find("message");
                error = text != nullptr ? text->text : "CDP 命令失败";
                return false;
            }
            if (const gjson::Value* value = document.find("result")) {
                result = *value;
            } else {
                result = gjson::Value{};
            }
            return true;
        }
    }

    void close() {
        if (websocket != nullptr) {
            WinHttpWebSocketClose(websocket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
            WinHttpCloseHandle(websocket);
            websocket = nullptr;
        }
        if (session != nullptr) {
            WinHttpCloseHandle(session);
            session = nullptr;
        }
    }
};

CdpBackend::CdpBackend(int port, const std::optional<std::string>& urlContains,
                       std::string& error)
    : impl_(std::make_unique<Impl>()) {
    const std::string body = httpGet(port, "/json/list", error);
    if (body.empty()) {
        if (error.empty()) {
            error = "调试端口没有返回数据";
        }
        return;
    }

    gjson::Value targets;
    std::string parseError;
    if (!gjson::Parser(body).parse(targets, parseError) ||
        targets.kind != gjson::Value::Kind::Array) {
        error = "无法解析 /json/list 响应";
        return;
    }

    struct Candidate {
        std::string url;
        std::string wsUrl;
    };
    std::vector<Candidate> candidates;
    for (const auto& target : targets.items) {
        const gjson::Value* type = target.find("type");
        const gjson::Value* url = target.find("url");
        const gjson::Value* ws = target.find("webSocketDebuggerUrl");
        if (type == nullptr || type->text != "page" || url == nullptr || ws == nullptr) {
            continue;
        }
        const std::string& pageUrl = url->text;
        const bool web = pageUrl.rfind("http://", 0) == 0 || pageUrl.rfind("https://", 0) == 0 ||
                         pageUrl.rfind("file://", 0) == 0;
        if (!web) {
            continue;
        }
        if (urlContains.has_value() && pageUrl.find(*urlContains) == std::string::npos) {
            continue;
        }
        candidates.push_back(Candidate{pageUrl, ws->text});
    }

    if (candidates.empty()) {
        error = "端口 " + std::to_string(port) + " 上没有可用的网页（内部页不算）";
        return;
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) { return a.url < b.url; });
    const Candidate& page = candidates.front();
    pageUrl_ = page.url;
    inputResource_ = "cdp:" + page.wsUrl;

    WsEndpoint endpoint;
    if (!parseWsUrl(page.wsUrl, endpoint)) {
        error = "webSocketDebuggerUrl 格式不正确";
        return;
    }
    if (!impl_->connect(endpoint, error)) {
        return;
    }
    gjson::Value ignored;
    std::string enableError;
    impl_->call("Runtime.enable", "{}", ignored, enableError);
    connected_ = true;
}

CdpBackend::~CdpBackend() {
    std::string ignored;
    releasePendingMouse(ignored);
    if (impl_ != nullptr) {
        impl_->close();
    }
}

bool CdpBackend::releasePendingMouse(std::string& error) {
    if (!pendingMouseRelease_) return true;
    gjson::Value ignored;
    if (!impl_->call("Input.dispatchMouseEvent",*pendingMouseRelease_,ignored,error)) {
        if (classifyBackendError(error)==BackendFailureKind::Transport) {
            connected_ = false;
            error = "CDP 补发鼠标释放失败，状态可能已发送：" + error;
        }
        return false;
    }
    pendingMouseRelease_.reset();
    return true;
}

bool CdpBackend::inputResource(int, int, bool, const std::optional<TargetSelector>&,
                               std::string& resource, std::string& error) {
    if (!connected_) { error = "CDP 未连接"; return false; }
    resource=inputResource_;
    return true;
}

bool CdpBackend::move(int, int, unsigned, std::string& error) {
    error = "CDP 后端不支持坐标移动；请使用 selector 目标";
    return false;
}

bool CdpBackend::buttonDown(int, int, MouseButton, bool, std::string& error) {
    error = "CDP 后端不支持坐标点击；请使用 selector 目标";
    return false;
}

bool CdpBackend::buttonUp(int, int, MouseButton, std::string& error) {
    error = "CDP 后端不支持坐标点击；请使用 selector 目标";
    return false;
}

bool CdpBackend::scroll(int, int, int, int, std::string& error) {
    error = "CDP 后端不支持坐标滚动；请使用 selector 目标";
    return false;
}

void CdpBackend::setTargetWaitMs(int milliseconds) {
    targetWaitMs_ = std::clamp(milliseconds, 100, 30000);
}

bool CdpBackend::resolveTarget(const TargetSelector& target, PointI& point, std::string& detail) {
    if (!target.isWeb()) {
        detail = "CDP 后端只支持 selector 目标";
        return false;
    }
    const std::string expression = buildElementExpression(target.value);
    const int attempts = std::clamp(targetWaitMs_ / 100, 1, 300);
    for (int attempt = 0; attempt < attempts; ++attempt) {
        gjson::Value result;
        std::string error;
        const std::string params = "{\"expression\":\"" + jsonEscape(expression) +
                                   "\",\"returnByValue\":true,\"awaitPromise\":true}";
        if (!impl_->call("Runtime.evaluate", params, result, error)) {
            detail = error;
            return false;
        }
        const gjson::Value* value = result.find("result");
        if (value != nullptr) {
            const gjson::Value* inner = value->find("value");
            if (inner != nullptr && inner->kind == gjson::Value::Kind::Object) {
                const gjson::Value* screenX = inner->find("screenX");
                const gjson::Value* screenY = inner->find("screenY");
                if (screenX != nullptr && screenY != nullptr) {
                    point.x = static_cast<int>(std::lround(screenX->number));
                    point.y = static_cast<int>(std::lround(screenY->number));
                    detail = "已定位页面元素";
                    return true;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    detail = "页面上没有匹配「" + target.value + "」的元素";
    return false;
}

bool CdpBackend::activateTarget(const TargetSelector& target, MouseButton button,
                                bool multiClick, std::string& error) {
    if (!target.isWeb()) {
        error = "CDP 后端只支持 selector 目标";
        return false;
    }
    const std::string expression = buildElementExpression(target.value);
    const std::string evaluateParams = "{\"expression\":\"" + jsonEscape(expression) +
                                      "\",\"returnByValue\":true,\"awaitPromise\":true}";
    gjson::Value result;
    if (!impl_->call("Runtime.evaluate", evaluateParams, result, error)) {
        return false;
    }
    const gjson::Value* remote = result.find("result");
    const gjson::Value* value = remote != nullptr ? remote->find("value") : nullptr;
    if (value == nullptr || value->kind != gjson::Value::Kind::Object) {
        error = "页面上没有匹配元素";
        return false;
    }
    const gjson::Value* x = value->find("x");
    const gjson::Value* y = value->find("y");
    if (x == nullptr || y == nullptr) {
        error = "无法计算元素坐标";
        return false;
    }

    const char* name = button == MouseButton::Right   ? "right"
                       : button == MouseButton::Middle ? "middle"
                                                       : "left";
    const int clickCount = multiClick ? 2 : 1;
    auto dispatch = [&](const char* type, int buttons) {
        const std::string params =
            std::string("{\"type\":\"") + type + "\",\"x\":" + std::to_string(x->number) +
            ",\"y\":" + std::to_string(y->number) + ",\"button\":\"" + name +
            "\",\"buttons\":" + std::to_string(buttons) + ",\"clickCount\":" +
            std::to_string(clickCount) + "}";
        gjson::Value ignored;
        if (std::string(type)=="mousePressed") {
            pendingMouseRelease_=std::string("{\"type\":\"mouseReleased\",\"x\":")+std::to_string(x->number)+
                ",\"y\":"+std::to_string(y->number)+",\"button\":\""+name+"\",\"buttons\":0,\"clickCount\":"+std::to_string(clickCount)+"}";
        }
        const bool ok=impl_->call("Input.dispatchMouseEvent",params,ignored,error);
        if (ok && std::string(type)=="mouseReleased") pendingMouseRelease_.reset();
        return ok;
    };

    // 与真实鼠标一致：先移动、再按下、最后抬起。
    const int buttonMask=button==MouseButton::Right ? 2 : button==MouseButton::Middle ? 4 : 1;
    if (!dispatch("mouseMoved", 0) || !dispatch("mousePressed", buttonMask) ||
        !dispatch("mouseReleased", 0)) {
        error = "CDP 派发点击事件失败";
        return false;
    }
    return true;
}

bool CdpBackend::scrollTarget(const TargetSelector& target, int deltaX, int deltaY,
                              std::string& error) {
    if (!target.isWeb()) {
        error = "CDP 后端只支持 selector 目标";
        return false;
    }
    const std::string expression = buildElementExpression(target.value);
    const std::string evaluateParams = "{\"expression\":\"" + jsonEscape(expression) +
                                      "\",\"returnByValue\":true,\"awaitPromise\":true}";
    gjson::Value result;
    if (!impl_->call("Runtime.evaluate", evaluateParams, result, error)) {
        return false;
    }
    const gjson::Value* remote = result.find("result");
    const gjson::Value* value = remote != nullptr ? remote->find("value") : nullptr;
    if (value == nullptr || value->kind != gjson::Value::Kind::Object) {
        error = "页面上没有匹配元素";
        return false;
    }
    const gjson::Value* x = value->find("x");
    const gjson::Value* y = value->find("y");
    if (x == nullptr || y == nullptr) {
        error = "无法计算元素坐标";
        return false;
    }

    // 浏览器滚动方向与滚轮增量相反：dy=-3（向上）对应 deltaY=+360。
    const std::string params =
        "{\"type\":\"mouseWheel\",\"x\":" + std::to_string(x->number) + ",\"y\":" +
        std::to_string(y->number) + ",\"deltaX\":" + std::to_string(deltaX * 120) +
        ",\"deltaY\":" + std::to_string(-deltaY * 120) + "}";
    gjson::Value ignored;
    if (!impl_->call("Input.dispatchMouseEvent", params, ignored, error)) {
        return false;
    }
    return true;
}

std::string CdpBackend::buildElementExpression(const std::string& selector) {
    const std::string prefix =
        "(() => {\n"
        "  const el = document.querySelector(\"";
    const std::string suffix =
        "\");\n"
        "  if (!el) return null;\n"
        "  el.scrollIntoView({ block: 'center', inline: 'center' });\n"
        "  const r = el.getBoundingClientRect();\n"
        "  const chromeHeight = Math.max(0, window.outerHeight - window.innerHeight);\n"
        "  const dpr = window.devicePixelRatio || 1;\n"
        "  const x = r.left + r.width / 2;\n"
        "  const y = r.top + r.height / 2;\n"
        "  return { x, y, screenX: (window.screenX + x) * dpr, "
        "screenY: (window.screenY + chromeHeight + y) * dpr };\n"
        "})()";
    return prefix + jsonEscape(selector) + suffix;
}

bool CdpBackend::dispatchKey(const Key& key, bool down, std::string& error) {
    const unsigned modifiers=keyModifiers(pressedKeys_);
    const std::string text=down ? keyText(key,modifiers) : std::string{};
    std::string params="{\"type\":\"" + std::string(down ? (text.empty() ? "rawKeyDown" : "keyDown") : "keyUp") +
        "\",\"key\":\"" + jsonEscape(keyValue(key,modifiers)) + "\",\"code\":\"" + jsonEscape(key.code) +
        "\",\"windowsVirtualKeyCode\":" + std::to_string(key.vk) +
        ",\"modifiers\":" + std::to_string(modifiers) + ",\"location\":" + std::to_string(key.location) +
        ",\"isKeypad\":" + (key.location==3 ? "true" : "false");
    if (!text.empty()) params += ",\"text\":\"" + jsonEscape(text) + "\",\"unmodifiedText\":\"" + jsonEscape(keyText(key,0)) + "\"";
    params += "}";
    gjson::Value ignored;
    if (impl_->call("Input.dispatchKeyEvent",params,ignored,error)) return true;
    if (classifyBackendError(error)==BackendFailureKind::Transport) {
        connected_ = false;
        error = "CDP 按键事件发送失败，状态可能已发送：" + error;
    }
    return false;
}

bool CdpBackend::keyDown(const Key& key, int x, int y, std::string& error) {
    (void)x; (void)y;
    if (std::any_of(pressedKeys_.begin(),pressedKeys_.end(),[&](const Key& held){return held.code==key.code;})) {
        error="按键已按下："+key.code; return false;
    }
    // 发送后超时也可能已生效，保留状态供退出时补发 keyUp。
    pressedKeys_.push_back(key);
    return dispatchKey(key,true,error);
}

bool CdpBackend::keyUp(const Key& key, std::string& error) {
    const auto before=pressedKeys_;
    std::erase_if(pressedKeys_,[&](const Key& held){return held.code==key.code;});
    if (!dispatchKey(key,false,error)) { pressedKeys_=before; return false; }
    return true;
}

std::unique_ptr<Backend> createBackend(BackendKind kind, const Options& options,
                                       std::string& error) {
    switch (kind) {
        case BackendKind::Wm:
            return std::make_unique<WmBackend>();
        case BackendKind::Uia:
            return std::make_unique<UiaBackend>();
        case BackendKind::Cdp: {
            auto backend = std::make_unique<CdpBackend>(options.cdpPort, options.cdpUrl, error);
            if (!backend->isConnected()) {
                return nullptr;
            }
            return backend;
        }
        case BackendKind::Physical:
            error = "physical 后端在本原型中未实现（默认也禁止移动真实光标）";
            return nullptr;
        case BackendKind::Auto:
            break;
    }
    error = "无法确定执行后端";
    return nullptr;
}

bool physicalAllowed(bool allowPhysical) {
    (void)allowPhysical;
    return false;
}
