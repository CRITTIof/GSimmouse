#include "win32.h"

#include <cwctype>
#include <cstring>
#include <vector>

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
        DeleteDC(dc);
        dc = nullptr;
        return false;
    }
    SelectObject(dc, bitmap);
    return true;
}

LRESULT CALLBACK overlayProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

const wchar_t kClassName[] = L"GSimmouseCppProto";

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

bool postClick(HWND hwnd, MouseButton button, int screenX, int screenY) {
    POINT client{screenX, screenY};
    if (ScreenToClient(hwnd, &client) == 0) {
        return false;
    }

    // lParam 打包客户区坐标：低 16 位 x，高 16 位 y。
    const LPARAM packed =
        static_cast<LPARAM>(((client.y & 0xFFFF) << 16) | (client.x & 0xFFFF));
    UINT down = WM_LBUTTONDOWN;
    UINT up = WM_LBUTTONUP;
    WPARAM modifier = MK_LBUTTON;
    if (button == MouseButton::Right) {
        down = WM_RBUTTONDOWN;
        up = WM_RBUTTONUP;
        modifier = MK_RBUTTON;
    } else if (button == MouseButton::Middle) {
        down = WM_MBUTTONDOWN;
        up = WM_MBUTTONUP;
        modifier = MK_MBUTTON;
    }

    // 只投递异步消息：SendMessage 会阻塞目标线程，违反"不干扰用户"。
    return PostMessageW(hwnd, WM_MOUSEMOVE, 0, packed) != 0 &&
           PostMessageW(hwnd, down, modifier, packed) != 0 &&
           PostMessageW(hwnd, up, 0, packed) != 0;
}

void pumpMessages() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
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

LayeredWindow::~LayeredWindow() {
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
    }
    if (bitmap_ != nullptr) {
        DeleteObject(bitmap_);
    }
    if (dc_ != nullptr) {
        DeleteDC(dc_);
    }
}

bool LayeredWindow::create(int width, int height, const std::wstring& title,
                           std::string& error) {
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

    const DWORD exStyle = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
                          WS_EX_NOACTIVATE | WS_EX_TOPMOST;
    hwnd_ = CreateWindowExW(exStyle, kClassName, title.c_str(), WS_POPUP, 0, 0, width, height,
                            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (hwnd_ == nullptr) {
        error = "CreateWindowExW 失败（错误码 " + std::to_string(GetLastError()) + "）";
        return false;
    }

    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, width, height,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);

    if (!createDib(width, height, dc_, bitmap_, bits_, error)) {
        return false;
    }
    width_ = width;
    height_ = height;
    return true;
}

bool LayeredWindow::present(int x, int y, int width, int height, const void* bgra) {
    if (bgra == nullptr || width <= 0 || height <= 0) {
        return false;
    }

    // ULW 的源 DC 尺寸必须与 psize 一致：每次尺寸变化都重建一块同尺寸 DIB。
    // 只让窗口变大而不换 DC，会出现"返回成功但不合成"的经典现象。
    if (width != width_ || height != height_) {
        if (bitmap_ != nullptr) {
            DeleteObject(bitmap_);
            bitmap_ = nullptr;
        }
        if (dc_ != nullptr) {
            DeleteDC(dc_);
            dc_ = nullptr;
        }
        std::string rebuildError;
        if (!createDib(width, height, dc_, bitmap_, bits_, rebuildError)) {
            return false;
        }
        width_ = width;
        height_ = height;
    }

    std::memcpy(bits_, bgra, static_cast<std::size_t>(width) * height * 4);

    // 先把窗口改成目标尺寸，再提交内容。
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, width, height,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);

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

    return UpdateLayeredWindowIndirect(hwnd_, &info) != 0;
}
