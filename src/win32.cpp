#include "win32.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_3.h>

#include "render.h"
#include <mmsystem.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <vector>

// D2D 工厂进程级共享：几何、画刷与合成层设备必须来自同一实例，否则跨工厂对象
// 在 Commit 时会报 D2DERR_WRONG_FACTORY。
ID2D1Factory* sharedD2dFactory() {
    static ID2D1Factory* factory = []() -> ID2D1Factory* {
        ID2D1Factory* created = nullptr;
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &created))) {
            return nullptr;
        }
        return created;
    }();
    return factory;
}

namespace {

bool createDib(int width, int height, HDC& dc, HBITMAP& bitmap, void*& bits,
               std::string& error) {
    dc = CreateCompatibleDC(nullptr);
    if (dc == nullptr) {
        error = "CreateCompatibleDC 失败（错误码 " + std::to_string(GetLastError()) + "）";
        return false;
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    // 负高度 = 自上而下，和绘制端的行序一致。
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    info.bmiHeader.biSizeImage = static_cast<DWORD>(width * height * 4);

    bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bitmap == nullptr || bits == nullptr) {
        error = "CreateDIBSection 失败（错误码 " + std::to_string(GetLastError()) + "）";
        if (bitmap != nullptr) {
            DeleteObject(bitmap);
            bitmap = nullptr;
        }
        bits = nullptr;
        DeleteDC(dc);
        dc = nullptr;
        return false;
    }
    SelectObject(dc, bitmap);
    return true;
}

LRESULT CALLBACK overlayProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    // 覆盖层永不接收输入：分层窗口靠 alpha 命中测试穿透，DirectComposition 窗口没有
    // 重定向表面，必须显式返回 HTTRANSPARENT，否则 WindowFromPoint 会命中它自己。
    if (message == WM_NCHITTEST) {
        return HTTRANSPARENT;
    }
    if (message == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATE;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

const wchar_t kClassName[] = L"GSimmouseCppProto";

// 可等待定时器的高精度标志；老 SDK 的头文件里没有这个常量。
constexpr DWORD kWaitableTimerHighResolution = 0x00000002u;

/// 毫秒 → 100 纳秒（SetWaitableTimer 的相对时间单位），向上取整避免提前唤醒。
long long toHundredNanoseconds(double milliseconds) {
    const double clamped = std::clamp(milliseconds, 0.0, 3600.0 * 1000.0);
    return static_cast<long long>(clamped * 10000.0 + 0.5);
}

}  // namespace

void setDpiAware() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}

ScreenMetrics virtualScreen() {
    ScreenMetrics metrics;
    metrics.x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    metrics.y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    metrics.width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    metrics.height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    return metrics;
}

ScreenMetrics primaryScreen() {
    ScreenMetrics metrics;
    metrics.x = 0;
    metrics.y = 0;
    metrics.width = GetSystemMetrics(SM_CXSCREEN);
    metrics.height = GetSystemMetrics(SM_CYSCREEN);
    return metrics;
}

POINT cursorPosition() {
    POINT point{};
    GetCursorPos(&point);
    return point;
}

HWND foregroundWindow() {
    return GetForegroundWindow();
}

unsigned int lastInputTick() {
    LASTINPUTINFO info{};
    info.cbSize = sizeof(LASTINPUTINFO);
    GetLastInputInfo(&info);
    return info.dwTime;
}

std::wstring utf8ToWide(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                           static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(),
                        length);
    return wide;
}

std::string wideToUtf8(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return {};
    }
    std::string narrow(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), narrow.data(),
                        length, nullptr, nullptr);
    return narrow;
}

namespace {

struct SearchContext {
    const std::wstring* needle;
    HWND found;
};

BOOL CALLBACK enumWindowsProc(HWND hwnd, LPARAM lparam) {
    auto* context = reinterpret_cast<SearchContext*>(lparam);
    if (!IsWindowVisible(hwnd)) {
        return TRUE;
    }
    const int length = GetWindowTextLengthW(hwnd);
    if (length <= 0) {
        return TRUE;
    }
    std::wstring title(static_cast<std::size_t>(length) + 1, L'\0');
    const int written = GetWindowTextW(hwnd, title.data(), length + 1);
    title.resize(written > 0 ? static_cast<std::size_t>(written) : 0);
    for (wchar_t& c : title) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    if (title.find(*context->needle) != std::wstring::npos) {
        context->found = hwnd;
        return FALSE;
    }
    return TRUE;
}

}  // namespace

HWND findWindowByTitle(const std::string& utf8Needle) {
    std::wstring needle = utf8ToWide(utf8Needle);
    for (wchar_t& c : needle) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    SearchContext context{&needle, nullptr};
    EnumWindows(enumWindowsProc, reinterpret_cast<LPARAM>(&context));
    return context.found;
}

HWND rootWindowAt(int x, int y) {
    POINT point{x, y};
    const HWND hit = WindowFromPoint(point);
    return hit == nullptr ? nullptr : GetAncestor(hit, GA_ROOT);
}

void pumpMessages() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

PreciseTimer::PreciseTimer() {
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, kWaitableTimerHighResolution,
                                    TIMER_ALL_ACCESS);
    if (timer_ == nullptr) {
        // 老系统没有高精度可等待定时器，退到 1ms 系统定时器精度。
        periodRaised_ = timeBeginPeriod(1) == TIMERR_NOERROR;
    }
}

PreciseTimer::~PreciseTimer() {
    if (timer_ != nullptr) {
        CancelWaitableTimer(timer_);
        CloseHandle(timer_);
        timer_ = nullptr;
    }
    if (periodRaised_) {
        timeEndPeriod(1);
        periodRaised_ = false;
    }
}

void PreciseTimer::sleepUntil(TimePoint deadline) {
    for (;;) {
        const TimePoint now = Clock::now();
        if (now >= deadline) {
            return;
        }
        const double remainingMs =
            std::chrono::duration<double, std::milli>(deadline - now).count();
        if (timer_ != nullptr) {
            LARGE_INTEGER due{};
            due.QuadPart = -toHundredNanoseconds(remainingMs);
            if (SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) == 0) {
                // 定时器不可用时宁可自旋，也不要丢帧。
                YieldProcessor();
                continue;
            }
            if (WaitForSingleObject(timer_, INFINITE) == WAIT_FAILED) {
                return;
            }
        } else if (remainingMs > 2.0) {
            Sleep(static_cast<DWORD>(remainingMs - 1.0));
        } else {
            // 尾段自旋：Sleep 的 1ms 粒度比一帧的预算还大。
            YieldProcessor();
        }
    }
}

void PreciseTimer::sleepMs(double milliseconds) {
    if (milliseconds <= 0.0) {
        return;
    }
    const auto span = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double, std::milli>(milliseconds));
    sleepUntil(Clock::now() + span);
}

Canvas::~Canvas() {
    if (bitmap_ != nullptr) {
        DeleteObject(bitmap_);
    }
    if (dc_ != nullptr) {
        DeleteDC(dc_);
    }
}

bool Canvas::create(int width, int height, std::string& error) {
    if (!createDib(width, height, dc_, bitmap_, bits_, error)) {
        return false;
    }
    width_ = width;
    height_ = height;
    return true;
}

LayeredWindow::~LayeredWindow() { destroy(); }

void LayeredWindow::destroy() {
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (bitmap_ != nullptr) {
        DeleteObject(bitmap_);
        bitmap_ = nullptr;
    }
    if (dc_ != nullptr) {
        DeleteDC(dc_);
        dc_ = nullptr;
    }
    bits_ = nullptr;
    width_ = 0;
    height_ = 0;
    presentedWidth_ = 0;
    presentedHeight_ = 0;
}

bool LayeredWindow::create(int canvasWidth, int canvasHeight, const std::wstring& title,
                           std::string& error) {
    // 分辨率变化时调用方会用新尺寸重复 create；先释放旧窗口与 DIB，
    // 否则旧 HWND/位图会泄漏，bits_ 也会停留在已失效的像素上。
    destroy();

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(WNDCLASSEXW);
        windowClass.lpfnWndProc = overlayProc;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.lpszClassName = kClassName;
        if (RegisterClassExW(&windowClass) == 0 &&
            GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            error = "RegisterClassExW 失败（错误码 " + std::to_string(GetLastError()) + "）";
            return false;
        }
        registered = true;
    }

    const int width = std::max(1, canvasWidth);
    const int height = std::max(1, canvasHeight);
    const DWORD exStyle = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
                          WS_EX_NOACTIVATE | WS_EX_TOPMOST;
    hwnd_ = CreateWindowExW(exStyle, kClassName, title.c_str(), WS_POPUP, 0, 0, width, height,
                            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (hwnd_ == nullptr) {
        error = "CreateWindowExW 失败（错误码 " + std::to_string(GetLastError()) + "）";
        return false;
    }

    // 分层窗口在第一次 UpdateLayeredWindowIndirect 之前不显示任何内容，
    // 因此这里只需要让它进入"可合成"状态，位置和尺寸留给 present 决定。
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);

    if (!createDib(width, height, dc_, bitmap_, bits_, error)) {
        // 窗口已经建好但画布失败：销毁它，让下一次 create 从干净状态开始。
        destroy();
        return false;
    }
    width_ = width;
    height_ = height;
    return true;
}

bool LayeredWindow::present(int x, int y, int width, int height, std::string& error) {
    if (hwnd_ == nullptr || dc_ == nullptr) {
        error = "分层窗口尚未创建（窗口句柄或画布为空）";
        return false;
    }
    if (width <= 0 || height <= 0) {
        error = "提交区域尺寸非法（" + std::to_string(width) + "x" + std::to_string(height) +
                "）";
        return false;
    }
    if (width > width_ || height > height_) {
        error = "提交区域 " + std::to_string(width) + "x" + std::to_string(height) + " 超出画布 " +
                std::to_string(width_) + "x" + std::to_string(height_) + "，需要先按新尺寸重建";
        return false;
    }

    POINT destination{x, y};
    SIZE size{width, height};
    POINT source{0, 0};
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;

    UPDATELAYEREDWINDOWINFO info{};
    info.cbSize = sizeof(UPDATELAYEREDWINDOWINFO);
    info.hdcDst = nullptr;
    info.pptDst = &destination;
    info.psize = &size;
    info.hdcSrc = dc_;
    info.pptSrc = &source;
    info.crKey = 0;
    info.pblend = &blend;
    info.dwFlags = ULW_ALPHA;
    info.prcDirty = nullptr;

    if (UpdateLayeredWindowIndirect(hwnd_, &info) == 0) {
        // 只有这个分支的错误码与本次提交有关；参数/状态问题不能拿 GetLastError 充数。
        const DWORD code = GetLastError();
        error = "UpdateLayeredWindowIndirect 失败（错误码 " + std::to_string(code) + "）";
        return false;
    }
    presentedWidth_ = width;
    presentedHeight_ = height;
    // 调用方通常先把窗口藏起来，等内容就绪再显示；提交成功即保证可见。
    if (!IsWindowVisible(hwnd_)) {
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    }
    return true;
}

bool LayeredWindow::present(int x, int y, int width, int height) {
    // 兼容旧签名（实时/多鼠标/键帽等调用点不在本次修改范围）：原因收集后丢弃。
    std::string ignored;
    return present(x, y, width, height, ignored);
}

bool LayeredWindow::present(int x, int y, int width, int height, const void* bgra,
                            std::string& error) {
    if (hwnd_ == nullptr) {
        error = "分层窗口尚未创建（窗口句柄为空）";
        return false;
    }
    if (bgra == nullptr) {
        error = "外部像素缓冲区为空，无法提交";
        return false;
    }
    if (width <= 0 || height <= 0) {
        error = "提交区域尺寸非法（" + std::to_string(width) + "x" + std::to_string(height) +
                "）";
        return false;
    }
    if (dc_ == nullptr || width != width_ || height != height_) {
        // 兼容非热点路径（键帽窗口）：尺寸变化（或上次重建失败）时重建 DIB，
        // 再整幅拷贝后提交。
        if (bitmap_ != nullptr) {
            DeleteObject(bitmap_);
            bitmap_ = nullptr;
        }
        if (dc_ != nullptr) {
            DeleteDC(dc_);
            dc_ = nullptr;
        }
        bits_ = nullptr;
        width_ = 0;
        height_ = 0;
        if (!createDib(width, height, dc_, bitmap_, bits_, error)) {
            return false;
        }
        width_ = width;
        height_ = height;
    }
    std::memcpy(bits_, bgra, static_cast<std::size_t>(width) * height * 4);
    return present(x, y, width, height, error);
}

bool LayeredWindow::present(int x, int y, int width, int height, const void* bgra) {
    // 兼容旧签名（键帽窗口在用）：原因收集后丢弃。
    std::string ignored;
    return present(x, y, width, height, bgra, ignored);
}

// ---------------------------------------------------------------------------
// DirectComposition 合成层
// ---------------------------------------------------------------------------

namespace {

/// 合成窗口：无重定向表面、点击穿透、不抢焦点、永远置顶。
constexpr DWORD kCompositionExStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT |
                                      WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST;

std::string hresultMessage(const char* what, HRESULT hr) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08lX", static_cast<unsigned long>(hr));
    return std::string(what) + " 失败（HRESULT " + buffer + "）";
}

/// 合成窗口与分层覆盖窗共用同一个窗口类。
bool ensureOverlayClass(std::string& error) {
    static bool registered = false;
    if (registered) {
        return true;
    }
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(WNDCLASSEXW);
    windowClass.lpfnWndProc = overlayProc;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = kClassName;
    if (RegisterClassExW(&windowClass) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = "RegisterClassExW 失败（错误码 " + std::to_string(GetLastError()) + "）";
        return false;
    }
    registered = true;
    return true;
}

template <typename T>
void safeRelease(T*& pointer) {
    if (pointer != nullptr) {
        pointer->Release();
        pointer = nullptr;
    }
}

}  // namespace

CompositionOverlay::~CompositionOverlay() { release(); }

ID2D1RenderTarget* CompositionOverlay::target() const { return dc_; }

void CompositionOverlay::release() {
    inFrame_ = false;
    safeRelease(clearBrush_);
    safeRelease(dc_);
    safeRelease(surface_);
    safeRelease(visual_);
    safeRelease(compTarget_);
    safeRelease(comp_);
    safeRelease(compDesktop_);
    safeRelease(d2dDevice_);
    safeRelease(dxgi_);
    safeRelease(d3d_);
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    screenX_ = screenY_ = width_ = height_ = 0;
}

bool CompositionOverlay::create(int width, int height, const std::wstring& title,
                                std::string& error) {
    release();
    if (!ensureOverlayClass(error)) {
        return false;
    }
    const ScreenMetrics screen = virtualScreen();
    screenX_ = screen.x;
    screenY_ = screen.y;
    width_ = std::max(1, width);
    height_ = std::max(1, height);

    // WS_EX_NOREDIRECTIONBITMAP：窗口没有重定向表面，内容全部来自合成视觉。
    const DWORD exStyle = kCompositionExStyle;
    hwnd_ = CreateWindowExW(exStyle, kClassName, title.c_str(), WS_POPUP, screenX_, screenY_,
                            width_, height_, nullptr, nullptr, GetModuleHandleW(nullptr),
                            nullptr);
    if (hwnd_ == nullptr) {
        error = "CreateWindowExW 失败（错误码 " + std::to_string(GetLastError()) + "）";
        return false;
    }

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                        D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL obtained = D3D_FEATURE_LEVEL_10_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                                   static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
                                   D3D11_SDK_VERSION, &d3d_, &obtained, nullptr);
    if (FAILED(hr)) {
        error = hresultMessage("D3D11CreateDevice", hr);
        release();
        return false;
    }
    hr = d3d_->QueryInterface(IID_PPV_ARGS(&dxgi_));
    if (FAILED(hr)) {
        error = hresultMessage("QueryInterface(IDXGIDevice)", hr);
        release();
        return false;
    }

    // 必须与几何/画刷共用同一个工厂：跨工厂的 D2D 对象会在 Commit 时报 D2DERR_WRONG_FACTORY。
    ID2D1Factory* factory = sharedD2dFactory();
    if (factory == nullptr) {
        error = "创建 D2D 工厂失败";
        release();
        return false;
    }
    factory->AddRef();
    ID2D1Factory1* factory1 = nullptr;
    hr = factory->QueryInterface(IID_PPV_ARGS(&factory1));
    factory->Release();
    if (FAILED(hr)) {
        error = hresultMessage("QueryInterface(ID2D1Factory1)", hr);
        release();
        return false;
    }
    // DCompositionCreateDevice2 必须拿到 ID2D1Device，不能只是 ID2D1Factory。
    hr = factory1->CreateDevice(dxgi_, &d2dDevice_);
    factory1->Release();
    if (FAILED(hr)) {
        error = hresultMessage("ID2D1Factory1::CreateDevice", hr);
        release();
        return false;
    }

    hr = DCompositionCreateDevice2(d2dDevice_, IID_PPV_ARGS(&compDesktop_));
    if (FAILED(hr)) {
        error = hresultMessage("DCompositionCreateDevice2", hr);
        release();
        return false;
    }
    hr = compDesktop_->QueryInterface(IID_PPV_ARGS(&comp_));
    if (FAILED(hr)) {
        error = hresultMessage("QueryInterface(IDCompositionDevice2)", hr);
        release();
        return false;
    }
    hr = comp_->CreateSurface(static_cast<UINT>(width_), static_cast<UINT>(height_),
                              DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED,
                              &surface_);
    if (FAILED(hr)) {
        error = hresultMessage("IDCompositionDevice2::CreateSurface", hr);
        release();
        return false;
    }
    // 首次更新必须覆盖整个表面：未初始化的表面上 DComp 会拒绝部分矩形更新（E_INVALIDARG）。
    {
        RECT full{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
        ID2D1DeviceContext* dc = nullptr;
        POINT offset{};
        hr = surface_->BeginDraw(&full, IID_PPV_ARGS(&dc), &offset);
        if (FAILED(hr)) {
            error = hresultMessage("初始化合成表面", hr);
            release();
            return false;
        }
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        ID2D1SolidColorBrush* clear = nullptr;
        dc->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f), &clear);
        if (clear != nullptr) {
            dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
            dc->FillRectangle(D2D1::RectF(0.0f, 0.0f, static_cast<float>(width_),
                                          static_cast<float>(height_)), clear);
            clear->Release();
        }
        hr = surface_->EndDraw();
        if (FAILED(hr)) {
            error = hresultMessage("初始化合成表面 EndDraw", hr);
            release();
            return false;
        }
    }
    hr = comp_->CreateVisual(&visual_);
    if (FAILED(hr)) {
        error = hresultMessage("IDCompositionDevice2::CreateVisual", hr);
        release();
        return false;
    }
    visual_->SetContent(surface_);
    hr = compDesktop_->CreateTargetForHwnd(hwnd_, TRUE, &compTarget_);
    if (FAILED(hr)) {
        error = hresultMessage("CreateTargetForHwnd", hr);
        release();
        return false;
    }
    compTarget_->SetRoot(visual_);
    hr = comp_->Commit();
    if (FAILED(hr)) std::fprintf(stderr, "[dcomp] 创建阶段 Commit 失败 surface=%dx%d\n", width_, height_);
    if (FAILED(hr)) {
        error = hresultMessage("IDCompositionDevice2::Commit", hr);
        release();
        return false;
    }

    SetWindowPos(hwnd_, HWND_TOPMOST, screenX_, screenY_, width_, height_,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    return true;
}

bool CompositionOverlay::beginFrame(const RECT& dirty, std::string& error) {
    if (surface_ == nullptr) {
        error = "合成表面尚未创建";
        return false;
    }
    if (inFrame_) {
        error = "上一合成帧尚未结束";
        return false;
    }
    RECT rect{};
    rect.left = std::clamp<LONG>(dirty.left, 0, width_);
    rect.top = std::clamp<LONG>(dirty.top, 0, height_);
    rect.right = std::clamp<LONG>(dirty.right, 0, width_);
    rect.bottom = std::clamp<LONG>(dirty.bottom, 0, height_);
    if (rect.right <= rect.left || rect.bottom <= rect.top) {
        rect = RECT{0, 0, 1, 1};
    }

    dc_ = nullptr;
    POINT offset{};
    HRESULT hr = surface_->BeginDraw(&rect, IID_PPV_ARGS(&dc_), &offset);
    if (FAILED(hr)) {
        char detail[256]{};
        std::snprintf(detail, sizeof detail, " rect=(%ld,%ld,%ld,%ld) surface=%dx%d",
                      static_cast<long>(rect.left), static_cast<long>(rect.top),
                      static_cast<long>(rect.right), static_cast<long>(rect.bottom), width_, height_);
        error = hresultMessage("IDCompositionSurface::BeginDraw", hr) + detail;
        return false;
    }
    hr = dc_->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f), &clearBrush_);
    if (FAILED(hr)) {
        error = hresultMessage("CreateSolidColorBrush", hr);
        safeRelease(dc_);
        surface_->EndDraw();
        return false;
    }
    inFrame_ = true;
    return true;
}

void CompositionOverlay::clearRect(const RECT& rect) {
    if (!inFrame_ || dc_ == nullptr || clearBrush_ == nullptr) {
        return;
    }
    const D2D1_RECT_F area = D2D1::RectF(static_cast<float>(rect.left),
                                         static_cast<float>(rect.top),
                                         static_cast<float>(rect.right),
                                         static_cast<float>(rect.bottom));
    // 只擦脏矩形：表面是持久的，不能整层清空（否则全屏每帧都要重画）。
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    dc_->FillRectangle(area, clearBrush_);
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
}

bool CompositionOverlay::endFrame(std::string& error) {
    if (!inFrame_) {
        return true;
    }
    inFrame_ = false;
    safeRelease(clearBrush_);
    safeRelease(dc_);
    const HRESULT hr = surface_->EndDraw();
    if (FAILED(hr)) {
        error = hresultMessage("IDCompositionSurface::EndDraw", hr);
        return false;
    }
    const HRESULT commit = comp_->Commit();
    if (FAILED(commit)) {
        error = hresultMessage("IDCompositionDevice2::Commit", commit);
        return false;
    }
    return true;
}

void CompositionOverlay::hide() {
    if (hwnd_ != nullptr) {
        ShowWindow(hwnd_, SW_HIDE);
    }
}

bool AutomationNotice::create(const ScreenMetrics& screen, bool enabled,
                              const std::string& text, unsigned color, double opacity,
                              int width, int topHeight, int fontSize,
                              std::string& error) {
    enabled_ = enabled;
    text_ = text;
    color_ = color;
    opacity_ = std::clamp(opacity, 0.0, 1.0);
    width_ = std::max(1, width);
    topHeight_ = std::max(24, topHeight);
    fontSize_ = std::max(8, fontSize);
    screen_ = screen;
    if (!enabled_) return true;
    return window_.create(screen.width, screen.height, L"GSimmouse 自动化提示", error);
}

bool AutomationNotice::present(const ScreenMetrics& screen) {
    // 兼容旧签名（live/multi_mouse 的调用点不在本次修改范围）：原因收集后丢弃。
    std::string ignored;
    return present(screen, ignored);
}

bool AutomationNotice::present(const ScreenMetrics& screen, std::string& error) {
    if (!enabled_) return true;
    // 显示器暂时不可用（拔插、休眠恢复的中间态）时本帧跳过，不让整轮运行失败。
    if (screen.width <= 0 || screen.height <= 0) return true;
    const bool geometryChanged = screen.width != screen_.width ||
                                 screen.height != screen_.height || screen.x != screen_.x ||
                                 screen.y != screen_.y;
    if (geometryChanged || window_.hwnd() == nullptr || window_.bits() == nullptr) {
        // 分辨率/缩放/换显示器会改变虚拟屏幕的尺寸或原点：按新几何重建整层。
        // 画布尺寸就是 DIB 尺寸，必须跟着新屏幕走，否则旧的 bits_ 装不下整屏。
        std::string rebuildError;
        if (!window_.create(screen.width, screen.height, L"GSimmouse 自动化提示", rebuildError)) {
            error = "重建自动化提示层失败（" + std::to_string(screen.width) + "x" +
                    std::to_string(screen.height) + " @(" + std::to_string(screen.x) + "," +
                    std::to_string(screen.y) + ")）：" + rebuildError;
            return false;
        }
        screen_ = screen;
    }
    const int width = screen.width;
    const int height = screen.height;
    auto* pixels = static_cast<unsigned char*>(window_.bits());
    if (pixels == nullptr) {
        error = "自动化提示层画布不可用（像素缓冲区为空）";
        return false;
    }

    const unsigned char r = static_cast<unsigned char>((color_ >> 16) & 0xFFu);
    const unsigned char g = static_cast<unsigned char>((color_ >> 8) & 0xFFu);
    const unsigned char b = static_cast<unsigned char>(color_ & 0xFFu);
    const int bandAlpha = static_cast<int>(std::lround(opacity_ * 255.0));
    const int edge = std::max(1, width_);

    // 提示层只有四条边的高光带：中间在构造上就是全透明，所以一次清零后
    // 只画边缘像素即可，不必整屏做浮点衰减。
    std::memset(pixels, 0, static_cast<std::size_t>(width) * height * 4);

    const auto verticalStrength = [&](int y) -> int {
        if (y < edge) return (255 * (edge - y)) / edge;
        if (y >= height - edge) return (255 * (y - (height - edge))) / edge;
        return 0;
    };
    const auto horizontalStrength = [&](int x) -> int {
        if (x < edge) return (255 * (edge - x)) / edge;
        if (x >= width - edge) return (255 * (x - (width - edge))) / edge;
        return 0;
    };
    // v/h 是 0..255 的边缘强度，四角用乘法叠加，避免横竖带交界处硬切换。
    const auto writePixel = [&](int x, int y, int v, int h) {
        const int edgeStrength = 255 - (((255 - v) * (255 - h) + 127) / 255);
        const int alpha = (edgeStrength * bandAlpha + 127) / 255;
        if (alpha <= 0) return;
        auto* p = pixels + (static_cast<std::size_t>(y) * width + x) * 4;
        // 直接写预乘 BGRA，省掉一遍整屏预乘。
        p[0] = static_cast<unsigned char>((b * alpha + 127) / 255);
        p[1] = static_cast<unsigned char>((g * alpha + 127) / 255);
        p[2] = static_cast<unsigned char>((r * alpha + 127) / 255);
        p[3] = static_cast<unsigned char>(alpha);
    };

    for (int y = 0; y < height; ++y) {
        const int v = verticalStrength(y);
        if (v == 0) continue;
        for (int x = 0; x < width; ++x) {
            writePixel(x, y, v, horizontalStrength(x));
        }
    }
    for (int y = edge; y < height - edge; ++y) {
        for (int x = 0; x < edge && x < width; ++x) {
            writePixel(x, y, 0, horizontalStrength(x));
        }
        for (int x = std::max(edge, width - edge); x < width; ++x) {
            writePixel(x, y, 0, horizontalStrength(x));
        }
    }

    HDC dc = window_.dc();
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    HFONT font = CreateFontW(-fontSize_, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                             L"Microsoft YaHei UI");
    HGDIOBJ old = SelectObject(dc, font);
    RECT rect{0, 0, width, topHeight_};
    const std::wstring wideText = utf8ToWide(text_);
    DrawTextW(dc, wideText.c_str(), -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, old);
    DeleteObject(font);

    // GDI 是批处理的：DrawTextW 只把绘制命令记入 DC 的批处理队列，像素未必已经落到 DIB。
    // 下面要直接读回 DIB 像素修正 alpha，必须先 GdiFlush() 冲刷队列，否则读到的是旧内容。
    GdiFlush();

    // 某些 GDI 路径会把文字像素的 alpha 清零；白色文字需要恢复提示层 alpha。
    // 文字只会落在顶部条带里，因此修正范围也只限这条带。
    const int textRows = std::min(topHeight_, height);
    for (int y = 0; y < textRows; ++y) {
        for (int x = 0; x < width; ++x) {
            auto* p = pixels + (static_cast<std::size_t>(y) * width + x) * 4;
            if (p[3] != 0) continue;  // 边缘带已经写过预乘值
            if (p[0] <= 200 || p[1] <= 200 || p[2] <= 200) continue;
            p[0] = static_cast<unsigned char>((p[0] * bandAlpha + 127) / 255);
            p[1] = static_cast<unsigned char>((p[1] * bandAlpha + 127) / 255);
            p[2] = static_cast<unsigned char>((p[2] * bandAlpha + 127) / 255);
            p[3] = static_cast<unsigned char>(bandAlpha);
        }
    }

    if (!window_.present(screen.x, screen.y, width, height, error)) {
        error = "提交自动化提示层失败：" + error;
        return false;
    }
    return true;
}

void AutomationNotice::hide() {
    if (window_.hwnd()) ShowWindow(window_.hwnd(), SW_HIDE);
}
