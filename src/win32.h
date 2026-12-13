//! Win32 封装：分层覆盖窗口、DIB、窗口查找与异步消息注入。
//!
//! 与 Rust 版一一对应，只做类型转换和错误收集，不掺业务逻辑。

#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <string>

enum class MouseButton { Left, Right, Middle };

void setDpiAware();

struct ScreenMetrics {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

ScreenMetrics virtualScreen();
/// 主显示器（0,0 起），用于轨迹的 primaryCenter 原点。
ScreenMetrics primaryScreen();
POINT cursorPosition();
HWND foregroundWindow();
unsigned int lastInputTick();

std::wstring utf8ToWide(const std::string& text);
std::string wideToUtf8(const std::wstring& text);

HWND findWindowByTitle(const std::string& utf8Needle);
HWND rootWindowAt(int x, int y);
void pumpMessages();

/// 一毫秒以下的帧节奏控制器。
///
/// 默认使用系统默认定时器（16ms 粒度）时，sleep_until 之后的首个判据经常差
/// 半毫秒，导致 60fps 的目标只能拿到 30fps。这里优先使用可等待定时器
/// （Windows 10 1803+ 的高精度模式），失败时把系统定时器精度提到 1ms 并在
/// 最后一段自旋，两条路径都能给出亚毫秒级唤醒。
class PreciseTimer {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    PreciseTimer();
    ~PreciseTimer();
    PreciseTimer(const PreciseTimer&) = delete;
    PreciseTimer& operator=(const PreciseTimer&) = delete;

    /// 睡到 deadline；已经过期时立即返回，不做任何等待。
    void sleepUntil(TimePoint deadline);
    /// 睡指定毫秒数。
    void sleepMs(double milliseconds);

    /// 是否拿到了亚毫秒级唤醒能力（可等待定时器或 1ms 定时器精度）。
    bool precise() const { return timer_ != nullptr || periodRaised_; }

private:
    HANDLE timer_ = nullptr;
    bool periodRaised_ = false;
};

// COM 接口前置声明：合成层的完整依赖只在 win32.cpp 里包含。
struct ID2D1RenderTarget;
struct ID2D1DeviceContext;
struct ID2D1SolidColorBrush;
struct ID2D1Device;
struct ID3D11Device;
struct IDXGIDevice;
struct IDCompositionDesktopDevice;
struct IDCompositionDevice2;
struct IDCompositionTarget;
struct IDCompositionVisual2;
struct IDCompositionSurface;

/// 一块 32bpp 自上而下 DIB，用作离屏画布。
class Canvas {
public:
    Canvas() = default;
    ~Canvas();
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    bool create(int width, int height, std::string& error);

    HDC dc() const { return dc_; }
    void* bits() const { return bits_; }
    int width() const { return width_; }
    int height() const { return height_; }

private:
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    void* bits_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

/// 分层窗口：内容完全由 DIB 决定，每帧用 UpdateLayeredWindowIndirect 提交。
///
/// DIB 按画布尺寸分配，尺寸不变时一直复用；只有重建窗口（分辨率/缩放/换显示器）
/// 时才随之重建。每帧只提交左上角的一小块区域，因此既没有整幅上传，也没有
/// DIB 到 DIB 的拷贝。
class LayeredWindow {
public:
    LayeredWindow() = default;
    ~LayeredWindow();
    LayeredWindow(const LayeredWindow&) = delete;
    LayeredWindow& operator=(const LayeredWindow&) = delete;

    /// canvasWidth/canvasHeight 是 DIB 尺寸；窗口本身的尺寸由 present 决定。
    /// 允许对已创建的窗口重复调用：内部先释放旧窗口与 DIB，再按新尺寸重建。
    bool create(int canvasWidth, int canvasHeight, const std::wstring& title,
                std::string& error);
    /// 释放窗口与 DIB；析构函数调用它，尺寸变化重建前也会先走这里。
    void destroy();
    /// 提交本窗口 DIB 左上角 width×height 的区域到屏幕坐标 (x, y)。
    /// 失败时 error 区分"状态/尺寸非法"与 UpdateLayeredWindowIndirect 的错误码。
    bool present(int x, int y, int width, int height, std::string& error);
    /// 兼容旧调用：丢弃具体原因（本任务范围外的调用点仍在使用旧签名）。
    bool present(int x, int y, int width, int height);
    /// 兼容旧调用：把外部 BGRA 像素拷进本窗口 DIB 后整幅提交（尺寸变化时重建 DIB）。
    bool present(int x, int y, int width, int height, const void* bgra, std::string& error);
    bool present(int x, int y, int width, int height, const void* bgra);

    HWND hwnd() const { return hwnd_; }
    HDC dc() const { return dc_; }
    void* bits() const { return bits_; }
    /// 最近一次提交的区域尺寸；未提交过时为 0。
    int width() const { return presentedWidth_; }
    int height() const { return presentedHeight_; }

private:
    HWND hwnd_ = nullptr;
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    void* bits_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    int presentedWidth_ = 0;
    int presentedHeight_ = 0;
};

//! DirectComposition 合成层：一块覆盖虚拟屏幕的表面，多个光标画进去后一次提交。
//!
//! 相比"每个光标一个分层窗口"，这里只有一次 Commit：合成器直接拿 GPU 纹理，
//! 不再有每窗 512×512 的 CPU→GDI 上传。表面是持久的，每帧只重画脏矩形。
class CompositionOverlay {
public:
    CompositionOverlay() = default;
    ~CompositionOverlay();
    CompositionOverlay(const CompositionOverlay&) = delete;
    CompositionOverlay& operator=(const CompositionOverlay&) = delete;

    /// 创建覆盖整个虚拟屏幕的合成窗口与 DComp 表面（失败时返回 false，调用方回退）。
    bool create(int width, int height, const std::wstring& title, std::string& error);
    bool available() const { return surface_ != nullptr; }
    /// 开启一帧；dirty 为屏幕坐标的最少重绘区域。
    bool beginFrame(const RECT& dirty, std::string& error);
    /// 用完全透明色擦掉一个矩形（COPY 混合，屏幕坐标）。
    void clearRect(const RECT& rect);
    /// 本帧的绘制目标：(0,0) 对应屏幕 (originX(), originY())。
    ID2D1RenderTarget* target() const;
    double originX() const { return static_cast<double>(screenX_); }
    double originY() const { return static_cast<double>(screenY_); }
    bool endFrame(std::string& error);
    void hide();
    HWND hwnd() const { return hwnd_; }
    int width() const { return width_; }
    int height() const { return height_; }

private:
    void release();

    HWND hwnd_ = nullptr;
    int screenX_ = 0;
    int screenY_ = 0;
    int width_ = 0;
    int height_ = 0;
    ID3D11Device* d3d_ = nullptr;
    IDXGIDevice* dxgi_ = nullptr;
    ID2D1Device* d2dDevice_ = nullptr;
    IDCompositionDesktopDevice* compDesktop_ = nullptr;
    IDCompositionDevice2* comp_ = nullptr;
    IDCompositionTarget* compTarget_ = nullptr;
    IDCompositionVisual2* visual_ = nullptr;
    IDCompositionSurface* surface_ = nullptr;
    ID2D1DeviceContext* dc_ = nullptr;
    ID2D1SolidColorBrush* clearBrush_ = nullptr;
    bool inFrame_ = false;
};

class AutomationNotice {
public:
    bool create(const ScreenMetrics& screen, bool enabled, const std::string& text,
                unsigned color, double opacity, int width, int topHeight,
                int fontSize, std::string& error);
    /// 提交提示层；屏幕尺寸或原点变化时按新几何重建窗口与 DIB，成功后才更新 screen_。
    /// 失败时 error 说明是重建失败还是提交失败，调用方可据此输出具体原因。
    bool present(const ScreenMetrics& screen, std::string& error);
    /// 兼容旧调用：丢弃具体原因（live/multi_mouse 的调用点不在本次修改范围）。
    bool present(const ScreenMetrics& screen);
    void hide();
    HWND hwnd() const { return window_.hwnd(); }
private:
    LayeredWindow window_;
    bool enabled_ = true;
    std::string text_;
    unsigned color_ = 0x2D9CDB;
    double opacity_ = 0.62;
    int topHeight_ = 48;
    int fontSize_ = 18;
    int width_ = 24;
    ScreenMetrics screen_;
};
